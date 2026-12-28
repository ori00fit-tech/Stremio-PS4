#include "stremio/service.h"

#include <algorithm>
#include <ctime>

#include "nlohmann/json.hpp"
#include "platform/files.h"
#include "stremio/release.h"
#include "stremio/stremio_core.h"

namespace stremio {
namespace {
using Json = nlohmann::json;
constexpr size_t kMaxAnswer = 16 * 1024 * 1024;  // long series have several MB
constexpr uint32_t kCachePlaces = 512;
constexpr size_t kLongQueue = 16;
// Going back to a page does not ask all add-ons again; addresses of films last longer.
constexpr uint64_t kStreamsUs = 5ull * 60 * 1000 * 1000;
constexpr size_t kStreamPlaces = 64, kLargestStreams = 512 * 1024;
constexpr uint64_t kSlowUs = 5 * 1000 * 1000;  // who took that long is not asked twice
constexpr int64_t kFreshSeconds = 3 * 60 * 60;  // what Cinemeta itself asks for
// Older lists are shown at once and fetched for the next time.
constexpr int64_t kShownSeconds = 3 * 24 * 60 * 60;

void send(const Json& command) {
    const std::string text = command.dump(-1, ' ', false, Json::error_handler_t::replace);
    core_command(text.data(), text.size());
}

// For the log, which people send around: the address of an add-on may contain the
// settings and keys of its user. What comes after the title may be a search, a list of
// what is in the library, or the name of a file.
std::string brief(const std::string& url) {
    const std::string path = url.substr(0, url.find('?'));
    for (const char* kind : {"/catalog/", "/meta/", "/stream/", "/subtitles/", "/manifest.json"})
        if (const size_t at = path.rfind(kind); at != std::string::npos) {
            size_t end = at;
            for (int parts = 0; parts < 3 && end != std::string::npos; ++parts) end = path.find('/', end + 1);
            return network::server_of(url) + " " + (end == std::string::npos ? path.substr(at + 1) : path.substr(at + 1, end - at) + "...");
        }
    return network::server_of(url);
}

// Can be sent twice without harm. Stremio's servers are also asked for things with POST.
bool only_reads(const std::string& method, const std::string& url) {
    if (method == "GET") return true;
    const std::string name = url.substr(url.rfind('/') + 1);
    return name == "addonCollectionGet" || name == "datastoreGet" || name == "datastoreMeta";
}
}  // namespace

struct Service::Callbacks {
    static Service& self(void* user) { return *static_cast<Service*>(user); }

    static void fetch(void* user, uint64_t id, const char* method, size_t method_size, const char* url,
                      size_t url_size, const char* body, size_t body_size) {
        Service& s = self(user);
        const platform::Lock lock(s.mutex_);
        Request r{id, {method, method_size}, {url, url_size}, {body, body_size}};
        r.list = r.url.find("/catalog/") != std::string::npos;
        s.requests_.push_back(std::move(r));
        s.arrived_.wake_one();
    }

    static void load(void* user, const char* key, size_t key_size, void* sink,
                     void (*take)(void*, const char*, size_t)) {
        std::string text;
        if (platform::read_file(self(user).storage_path({key, key_size}), text)) take(sink, text.data(), text.size());
    }

    static bool store(void* user, const char* key, size_t key_size, const char* data, size_t size) {
        const std::string path = self(user).storage_path({key, key_size});
        if (data) return platform::replace_file(path, {data, size}, true);  // the profile has the key of the account
        platform::remove_file(path);
        return true;
    }

    template <class T>
    static void replace(Service& s, std::shared_ptr<const T>& place, const std::string& json) {
        auto fresh = std::make_shared<T>();
        if (!parse(json, *fresh)) return s.options_.log("stremio: unreadable content");
        std::shared_ptr<const T> old = std::move(fresh);
        const platform::Lock lock(s.mutex_);
        place.swap(old);  // `old` goes after the lock
        ++s.version_;
    }

    static void state(void* user, const char* part, size_t part_size, const char* json, size_t json_size) {
        Service& s = self(user);
        const std::string name(part, part_size), text(json, json_size);
        if (name == "board") replace(s, s.board_, text);
        if (name == "search") replace(s, s.search_, text);
        if (name == "discover") replace(s, s.discover_, text);
        if (name == "history") replace(s, s.history_, text);
        if (name == "subtitles") replace(s, s.subtitles_, text);
        if (name == "languages") replace(s, s.languages_, text);
        if (name == "addons") replace(s, s.addons_, text);
        if (name == "library") replace(s, s.library_, text);
        if (name == "account") replace(s, s.account_, text);
        if (name == "server") replace(s, s.server_, text);
        if (name == "addon") replace(s, s.addon_page_, text);
        if (name == "details") replace(s, s.details_, text);
    }

    static void log(void* user, const char* text, size_t size) { self(user).options_.log({text, size}); }
};

Service::Service(Options options)
    : options_(std::move(options)),
      cache_(options_.cache, kCachePlaces),
      board_(std::make_shared<Catalogs>()),
      search_(std::make_shared<Catalogs>()),
      history_(std::make_shared<Catalogs>()),
      library_(std::make_shared<Catalogs>()),
      discover_(std::make_shared<Discover>()),
      details_(std::make_shared<Details>()),
      subtitles_(std::make_shared<AddonSubtitles>()),
      languages_(std::make_shared<Languages>()),
      addons_(std::make_shared<Addons>()),
      addon_page_(std::make_shared<AddonPage>()),
      account_(std::make_shared<Account>()),
      server_(std::make_shared<Server>()) {}

Service::~Service() {
    core_stop();
    core_.join();
    {
        const platform::Lock lock(mutex_);
        stop_ = true;
        arrived_.wake_all();
    }
    for (auto& worker : workers_) worker.join();
}

void Service::start() {
    for (auto& worker : workers_)
        if (!worker.start("stremio web", 256 * 1024, [this] { work(); })) options_.log("stremio: no web thread");
    const bool ok = core_.start("stremio core", 2 * 1024 * 1024, [this] {
        const CoreHost host = {this,          Callbacks::fetch, Callbacks::load,
                               Callbacks::store, Callbacks::state, Callbacks::log};
        core_run(&host);
    });
    if (!ok) options_.log("stremio: no core thread");
}

std::string Service::storage_path(const std::string& key) const { return options_.storage + "/" + key + ".json"; }

// With mutex_ held. The lists of the home screen never take all workers: the page of a
// film that is opened meanwhile would have to wait for them.
bool Service::next(Request& request) {
    auto at = std::find_if(requests_.begin(), requests_.end(), [](const Request& r) { return !r.list; });
    if (at == requests_.end() && lists_ < kWorkers - 1) at = requests_.begin();
    if (at == requests_.end()) return false;
    request = std::move(*at);
    requests_.erase(at);
    lists_ += request.list;
    return true;
}

void Service::work() {
    const auto web = options_.web();
    for (;;) {
        Request request;
        size_t waiting = 0;
        {
            const platform::Lock lock(mutex_);
            while (!stop_ && !next(request)) arrived_.wait(mutex_);
            if (stop_) return;
            waiting = requests_.size();
        }
        if (waiting >= kLongQueue) options_.log("web: " + std::to_string(waiting) + " requests are waiting");
        answer(*web, request);
        if (!request.list) continue;
        const platform::Lock lock(mutex_);
        --lists_;
        arrived_.wake_one();
    }
}

// Catalogs and descriptions are kept: they load at once the next time, and are still
// there without a network. Streams are not: their addresses may be short-lived.
void Service::answer(network::Web& web, const Request& request) {
    const uint64_t start = platform::now_us();
    const std::string where = brief(request.url);
    const bool secret = network::is_private(request.url);
    // Whether the streaming server is there has to be seen now.
    const bool keep = request.method == "GET" && !secret && request.url.compare(0, 7, "http://") != 0 && request.url.find("/settings") == std::string::npos && request.url.find("/stream/") == std::string::npos;
    const auto now = static_cast<int64_t>(std::time(nullptr));
    std::string kept;
    int64_t kept_at = 0;
    const bool have = keep && cache_.load(request.url, kept, kept_at);
    const char* source = "kept";
    network::Reply reply;
    const bool streams = request.method == "GET" && request.url.compare(0, 17, "http://127.0.0.1:") != 0 && request.url.find("/stream/") != std::string::npos;
    if (streams) {
        const platform::Lock lock(mutex_);
        if (const auto at = streams_.find(request.url); at != streams_.end() && start - at->second.at_us < kStreamsUs) {
            reply.status = 200;
            reply.body = at->second.body;
        } else if (const auto other = asking_.find(request.url); other != asking_.end()) {
            other->second.push_back(request.id);  // gets the same answer
            return;
        } else {
            asking_[request.url];
        }
    }
    const int64_t age = now - kept_at;
    bool good = have && age >= 0 && request.id != 0 && age < (request.list ? kShownSeconds : kFreshSeconds);
    if (good) {
        const platform::Lock lock(mutex_);
        good = kept_at >= reload_at_;
        if (good && age >= kFreshSeconds) {
            Request later = request;
            later.id = 0;  // nobody waits for it
            requests_.push_back(std::move(later));
            arrived_.wake_one();
        }
    }
    if (reply.status == 200) {
        // from the last minutes
    } else if (good) {
        reply.status = 200;
        reply.body = std::move(kept);
    } else {
        source = "web";
        bool asked = false;
        // stremio-server on this machine: there is none.
        if (request.url.compare(0, 17, "http://127.0.0.1:") == 0) reply.error = "no local server";
        else if (troubled_.known(request.url, reply, start)) source = "not asked";
        else {
            reply = web.request(request.method, request.url, request.body, kMaxAnswer);
            asked = true;
        }
        // Busy servers and lost connections often work a moment later.
        if (asked && only_reads(request.method, request.url) && platform::now_us() - start < kSlowUs &&
            reply.error.compare(0, 3, "CA:") != 0 && (reply.status == 0 || reply.status == 429 || reply.status >= 500)) {
            platform::sleep_us(1500 * 1000);
            reply = web.request(request.method, request.url, request.body, kMaxAnswer);
        }
        const auto has = [&](const char* name) { return reply.body.find(name) != std::string::npos; };
        if (asked) troubled_.answered(request.url, reply, start, platform::now_us());
        if (reply.status == 200) {
            if (keep) cache_.store(request.url, reply.body, now);
            if (streams && reply.body.size() <= kLargestStreams && (has("\"url\"") || has("\"infoHash\""))) {
                const platform::Lock lock(mutex_);
                streams_[request.url] = {reply.body, platform::now_us()};
                if (streams_.size() > kStreamPlaces)
                    streams_.erase(std::min_element(streams_.begin(), streams_.end(), [](const auto& a, const auto& b) { return a.second.at_us < b.second.at_us; }));
            }
        } else if (have) {
            options_.log("web: " + where + ": " + (reply.status ? "HTTP " + std::to_string(reply.status) : reply.error));
            source = "old";
            reply.status = 200;
            reply.body = std::move(kept);
        }
    }
    if (reply.status == 200 && request.url.find("/subtitles/") != std::string::npos) reply.body = with_release_names(reply.body);
    const std::string& body = reply.status ? reply.body : reply.error;
    // Whether a code was confirmed is asked every few seconds.
    if (!secret || request.method != "GET" || reply.status != 200) options_.log("web: " + where + " -> " + std::to_string(reply.status) + " " + source + ", " +
                 std::to_string(reply.body.size() / 1024) + " KB, " +
                 std::to_string((platform::now_us() - start) / 1000) + " ms" + (reply.status ? "" : ", " + reply.error));
    std::vector<uint64_t> waiting{request.id};
    if (streams) {
        const platform::Lock lock(mutex_);
        if (const auto others = asking_.find(request.url); others != asking_.end()) {
            waiting.insert(waiting.end(), others->second.begin(), others->second.end());
            asking_.erase(others);
        }
    }
    for (const uint64_t id : waiting)
        if (id != 0) core_fetch_done(id, static_cast<uint32_t>(reply.status), body.data(), body.size());
}

void Service::load_board() { send({{"command", "board"}}); }
void Service::load_board_rows(int from, int to) { send({{"command", "board_rows"}, {"from", from}, {"to", to}}); }
void Service::search(const std::string& query) { send({{"command", "search"}, {"query", query}}); }
void Service::discover(const Wish& w) {
    send({{"command", "discover"}, {"wish", {{"type", w.type}, {"list", w.list}, {"genre", w.genre}, {"year", w.year}, {"others", w.others}}}});
}
void Service::discover_more() { send({{"command", "discover_more"}}); }
void Service::open_details(const std::string& type, const std::string& id, const std::string& video) {
    Json command = {{"command", "details"}, {"type", type}, {"id", id}};
    if (!video.empty()) command["video"] = video;
    send(command);
}
void Service::look_for_languages(const std::string& type, const std::string& video) { send({{"command", "languages"}, {"type", type}, {"video", video}}); }
void Service::ahead(const std::string& type, const std::string& id, const std::string& video) {
    send({{"command", "ahead"}, {"type", type}, {"id", id}, {"video", video}});
}
void Service::close_details() { send({{"command", "close_details"}}); }
void Service::ask_all() {
    troubled_.forgive();
    const platform::Lock lock(mutex_);
    streams_.clear();
}
void Service::retry(bool all) {
    troubled_.forgive();
    if (all) {
        const platform::Lock lock(mutex_);
        reload_at_ = static_cast<int64_t>(std::time(nullptr));
    }
    send({{"command", "retry"}});
}
void Service::play_started(const std::string& url) { send({{"command", "play_started"}, {"url", url}}); }
void Service::play_at(uint64_t ms, uint64_t length_ms, bool jumped) {
    send({{"command", "play_at"}, {"time", ms}, {"duration", length_ms}, {"jumped", jumped}});
}
void Service::play_ended(bool failed) { send({{"command", "play_ended"}, {"failed", failed}}); }
void Service::stop_watching(const std::string& id) { send({{"command", "stop_watching"}, {"id", id}}); }
void Service::forget(const std::string& id) { send({{"command", "forget"}, {"id", id}}); }
void Service::check_addon(const std::string& address) { send({{"command", "check_addon"}, {"address", address}}); }
void Service::close_addon() { send({{"command", "close_addon"}}); }
void Service::install_addon() { send({{"command", "install_addon"}}); }
void Service::remove_addon(const std::string& url) { send({{"command", "remove_addon"}, {"url", url}}); }
void Service::set_watched(const std::string& video, bool watched) { send({{"command", "watched"}, {"id", video}, {"watched", watched}}); }
void Service::save(bool saved) { send({{"command", "save"}, {"saved", saved}}); }
void Service::sign_in() { send({{"command", "sign_in"}}); }
void Service::check_sign_in() { send({{"command", "check_sign_in"}}); }
void Service::cancel_sign_in() { send({{"command", "cancel_sign_in"}}); }
void Service::sign_out() { send({{"command", "sign_out"}}); }
void Service::set_torrents(bool on) { send({{"command", "torrents"}, {"on", on}}); }
void Service::set_server(const std::string& address) { send({{"command", "server"}, {"address", address}}); }
void Service::sync() { send({{"command", "sync"}}); }
void Service::restore_addons() { send({{"command", "standard_addons"}}); }

std::shared_ptr<const Catalogs> Service::board() const {
    const platform::Lock lock(mutex_);
    return board_;
}
std::shared_ptr<const Catalogs> Service::search_results() const {
    const platform::Lock lock(mutex_);
    return search_;
}
std::shared_ptr<const Discover> Service::discovered() const {
    const platform::Lock lock(mutex_);
    return discover_;
}
std::shared_ptr<const Catalogs> Service::history() const {
    const platform::Lock lock(mutex_);
    return history_;
}
std::shared_ptr<const Details> Service::details() const {
    const platform::Lock lock(mutex_);
    return details_;
}
std::shared_ptr<const Languages> Service::languages() const {
    const platform::Lock lock(mutex_);
    return languages_;
}
std::shared_ptr<const AddonSubtitles> Service::subtitles() const {
    const platform::Lock lock(mutex_);
    return subtitles_;
}
std::shared_ptr<const Addons> Service::addons() const {
    const platform::Lock lock(mutex_);
    return addons_;
}
std::shared_ptr<const AddonPage> Service::addon_page() const {
    const platform::Lock lock(mutex_);
    return addon_page_;
}
std::shared_ptr<const Catalogs> Service::library() const {
    const platform::Lock lock(mutex_);
    return library_;
}
std::shared_ptr<const Account> Service::account() const {
    const platform::Lock lock(mutex_);
    return account_;
}
std::shared_ptr<const Server> Service::server() const {
    const platform::Lock lock(mutex_);
    return server_;
}
uint32_t Service::version() const {
    const platform::Lock lock(mutex_);
    return version_;
}

}  // namespace stremio
