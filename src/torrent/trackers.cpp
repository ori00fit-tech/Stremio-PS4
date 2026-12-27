#include "torrent/trackers.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "server/socket.h"
#include "torrent/metadata.h"

namespace torrent {
namespace {

constexpr int kWanted = 100;
constexpr uint16_t kPort = 6881;  // has to be named, but nobody is let in

void put32(std::string& out, uint32_t n) {
    for (int shift = 24; shift >= 0; shift -= 8) out += static_cast<char>(n >> shift);
}
uint32_t get32(const std::string& in, size_t at) {
    uint32_t n = 0;
    for (size_t i = 0; i < 4; ++i) n = n << 8 | static_cast<uint8_t>(in[at + i]);
    return n;
}

std::string escaped(const std::string& bytes) {
    static const char digits[] = "0123456789ABCDEF";
    std::string out;
    for (const char c : bytes) {
        const auto b = static_cast<uint8_t>(c);
        out += '%';
        out += digits[b >> 4];
        out += digits[b & 15];
    }
    return out;
}

struct Closed {
    int id;
    ~Closed() { if (id >= 0) server::close_socket(id); }
};

}  // namespace

void read_peers(const char* data, size_t size, std::vector<Address>& out) {
    for (size_t at = 0; at + 6 <= size && out.size() < 1000; at += 6) {
        const auto* p = reinterpret_cast<const uint8_t*>(data + at);
        out.push_back({uint32_t{p[0]} << 24 | uint32_t{p[1]} << 16 | uint32_t{p[2]} << 8 | p[3], static_cast<uint16_t>(p[4] << 8 | p[5])});
    }
}

bool parse_answer(const std::string& body, std::vector<Address>& peers, uint32_t& interval) {
    Value v;
    if (parse(body, v) == 0 || v["failure reason"].kind != Value::Kind::None) return false;
    interval = static_cast<uint32_t>(std::clamp<int64_t>(v["interval"].number_or(1800), 0, 86400));
    const Value& list = v["peers"];
    if (list.kind == Value::Kind::Text) read_peers(list.text.data(), list.text.size(), peers);
    for (const Value& p : list.list) {
        Address a;
        if (const auto ip = std::string(p["ip"].text); !ip.empty() && ip.find_first_not_of("0123456789.") == std::string::npos && server::resolve(ip, a.host)) {
            a.port = static_cast<uint16_t>(p["port"].number_or(0));
            peers.push_back(a);
        }
    }
    return list.kind != Value::Kind::None;
}

void Trackers::start(const Hash& hash, const std::string& peer_id, const std::vector<std::string>& urls, FetcherFactory fetchers,
                     Found found, std::function<bool()> lonely) {
    stop();
    stopped_ = false;
    answered_ = 0;
    hash_ = hash;
    peer_id_ = peer_id;
    found_ = std::move(found);
    lonely_ = std::move(lonely);
    trackers_.clear();
    for (std::string url : urls) {
        if (url.compare(0, 8, "tracker:") == 0) url.erase(0, 8);
        const bool known = std::any_of(trackers_.begin(), trackers_.end(), [&](const Tracker& t) { return t.url == url; });
        const bool web = url.compare(0, 7, "http://") == 0 || url.compare(0, 8, "https://") == 0;
        if (known || trackers_.size() >= kMost || (url.compare(0, 6, "udp://") != 0 && !(web && fetchers))) continue;
        trackers_.emplace_back().url = url;
    }
    const size_t threads = std::min<size_t>(kThreads, trackers_.size());
    fetchers_.clear();
    for (size_t i = 0; i < threads; ++i) fetchers_.push_back(fetchers ? fetchers() : nullptr);
    for (size_t i = 0; i < threads; ++i)
    {
        ++running_;
        const bool ok = threads_[i].start("tracker", 512 * 1024, [this, f = fetchers_[i].get()] {
            run(f);
            --running_;
        });
        if (!ok) --running_;
    }
}

void Trackers::ask_to_stop() {
    stopped_ = true;
    for (const auto& f : fetchers_)
        if (f) f->cancel();
}

void Trackers::stop() {
    ask_to_stop();
    for (auto& t : threads_) t.join();
}

void Trackers::run(Fetcher* fetcher) {
    while (!stopped_) {
        Tracker* tracker = nullptr;
        {
            const platform::Lock lock(mutex_);
            const uint64_t now = platform::now_us();
            for (Tracker& t : trackers_)
                if (!t.busy && t.next_us <= now && (!tracker || t.next_us < tracker->next_us)) tracker = &t;
            if (tracker) tracker->busy = true;
        }
        if (!tracker) {
            platform::sleep_us(50 * 1000);
            continue;
        }
        std::vector<Address> peers;
        uint32_t interval = 0;
        const bool ok = ask(tracker->url, fetcher, peers, interval);
        if (stopped_) return;
        if (!peers.empty()) found_(peers);
        const bool lonely = lonely_();
        const platform::Lock lock(mutex_);
        if (ok && !tracker->answered) {
            tracker->answered = true;
            ++answered_;
        }
        tracker->failures = ok ? 0 : tracker->failures + 1;
        // Whoever has found nobody asks again soon, but politely.
        const uint32_t pause = !ok ? std::min(15u << std::min(tracker->failures - 1, 5u), 600u) : lonely ? 30 : std::clamp(interval, 60u, 1800u);
        tracker->next_us = platform::now_us() + uint64_t{pause} * 1000000;
        tracker->busy = false;
    }
}

bool Trackers::ask(const std::string& url, Fetcher* fetcher, std::vector<Address>& peers, uint32_t& interval) {
    if (url.compare(0, 6, "udp://") == 0) return ask_udp(url, peers, interval);
    std::string body;
    const std::string question = url + (url.find('?') == std::string::npos ? "?" : "&") + "info_hash=" +
                                 escaped(std::string(hash_.begin(), hash_.end())) + "&peer_id=" + escaped(peer_id_) + "&port=" + std::to_string(kPort) +
                                 "&uploaded=0&downloaded=0&left=1&compact=1&event=started&numwant=" + std::to_string(kWanted);
    return fetcher && fetcher->fetch(question, body) && parse_answer(body, peers, interval);
}

// UDP loses packets: it is asked twice, for 3 s each.
int64_t Trackers::exchange(int socket, const std::string& question, std::string& answer) {
    for (int tries = 0; tries < 2 && !stopped_; ++tries) {
        server::send_some(socket, question.data(), question.size());
        for (const uint64_t until = platform::now_us() + 3000 * 1000; platform::now_us() < until && !stopped_;) {
            answer.resize(2048);
            const int64_t n = server::receive(socket, answer.data(), answer.size());
            answer.resize(static_cast<size_t>(std::max<int64_t>(n, 0)));
            // Action and number of the question; an answer to another one is not for us.
            if (n >= 8 && answer.compare(4, 4, question, 12, 4) == 0) return n;
            if (n < 0 && !server::would_wait(n)) return n;  // nobody is there
            if (n < 0) platform::sleep_us(10 * 1000);
        }
    }
    return -1;
}

bool Trackers::ask_udp(const std::string& url, std::vector<Address>& peers, uint32_t& interval) {
    const std::string server = url.substr(6, url.find('/', 6) == std::string::npos ? std::string::npos : url.find('/', 6) - 6);
    const size_t colon = server.rfind(':');
    const int port = colon == std::string::npos ? 80 : std::atoi(server.c_str() + colon + 1);
    uint32_t host = 0;
    if (port <= 0 || port > 65535 || !server::resolve(server.substr(0, colon), host)) return false;
    const Closed socket{server::open_socket(false)};
    if (socket.id < 0 || server::connect_to(socket.id, host, static_cast<uint16_t>(port)) < 0 || server::do_not_wait(socket.id) < 0) return false;

    const auto number = static_cast<uint32_t>(platform::now_us() * 2654435761u ^ host);
    std::string question("\0\0\x04\x17\x27\x10\x19\x80\0\0\0\0", 12), answer;
    put32(question, number);
    if (exchange(socket.id, question, answer) < 16 || get32(answer, 0) != 0) return false;
    question = answer.substr(8, 8);
    put32(question, 1);
    put32(question, number + 1);
    question.append(reinterpret_cast<const char*>(hash_.data()), hash_.size());
    question += peer_id_;
    for (const uint32_t n : {0u, 0u, 0u, 1u, 0u, 0u, 2u, 0u, number, static_cast<uint32_t>(kWanted)}) put32(question, n);  // the 2: started
    question += static_cast<char>(kPort >> 8);
    question += static_cast<char>(kPort & 255);
    if (exchange(socket.id, question, answer) < 20 || get32(answer, 0) != 1) return false;
    interval = get32(answer, 8);
    read_peers(answer.data() + 20, answer.size() - 20, peers);
    return true;
}

}  // namespace torrent
