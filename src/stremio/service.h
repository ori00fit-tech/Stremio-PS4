// Runs stremio-core on a thread of its own and answers its requests.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "network/disk_cache.h"
#include "network/troubled.h"
#include "network/web.h"
#include "platform/threads.h"
#include "stremio/content.h"
#include "stremio/library.h"

namespace stremio {

class Service : public Library {
public:
    struct Options {
        network::WebFactory web;
        std::string storage;  // folder of the library's own data, has to exist
        std::string cache;    // folder of kept answers, has to exist; "" for none
        std::function<void(const std::string&)> log;  // from any thread
    };

    // There can only be one in the life of the process.
    explicit Service(Options options);
    ~Service() override;

    void start();

    void load_board() override;
    void load_board_rows(int from, int to) override;
    void search(const std::string& query) override;
    void discover(const Wish& wish) override;
    void discover_more() override;
    void open_details(const std::string& type, const std::string& id, const std::string& video) override;
    void close_details() override;
    void look_for_languages(const std::string& type, const std::string& video) override;
    void ahead(const std::string& type, const std::string& id, const std::string& video) override;
    void retry(bool all) override;
    void ask_all() override;
    void play_started(const std::string& url) override;
    void play_at(uint64_t ms, uint64_t length_ms, bool jumped) override;
    void play_ended(bool failed) override;
    void stop_watching(const std::string& id) override;
    void forget(const std::string& id) override;
    void check_addon(const std::string& address) override;
    void close_addon() override;
    void install_addon() override;
    void remove_addon(const std::string& url) override;
    void restore_addons() override;
    void save(bool saved) override;
    void set_watched(const std::string& video, bool watched) override;
    void sign_in() override;
    void check_sign_in() override;
    void cancel_sign_in() override;
    void sign_out() override;
    void set_server(const std::string& address) override;
    void set_torrents(bool on) override;
    void sync() override;
    std::shared_ptr<const Catalogs> board() const override;
    std::shared_ptr<const Catalogs> search_results() const override;
    std::shared_ptr<const Discover> discovered() const override;
    std::shared_ptr<const Catalogs> history() const override;
    std::shared_ptr<const Details> details() const override;
    std::shared_ptr<const AddonSubtitles> subtitles() const override;
    std::shared_ptr<const Languages> languages() const override;
    std::shared_ptr<const Addons> addons() const override;
    std::shared_ptr<const AddonPage> addon_page() const override;
    std::shared_ptr<const Catalogs> library() const override;
    std::shared_ptr<const Account> account() const override;
    std::shared_ptr<const Server> server() const override;
    uint32_t version() const override;

private:
    struct Request {
        uint64_t id = 0;
        std::string method, url, body;
        bool list = false;  // one of many, the others go first
    };
    struct Callbacks;
    static constexpr int kWorkers = 6;

    void work();
    bool next(Request& request);
    void answer(network::Web& web, const Request& request);
    std::string storage_path(const std::string& key) const;

    const Options options_;
    network::DiskCache cache_;
    network::Troubled troubled_;
    platform::Thread core_, workers_[kWorkers];

    mutable platform::Mutex mutex_{"stremio"};  // guards everything below
    platform::Condition arrived_{"stremio"};
    std::deque<Request> requests_;
    struct Streams {
        std::string body;
        uint64_t at_us = 0;
    };
    std::map<std::string, Streams> streams_;  // of the last minutes, by address
    std::map<std::string, std::vector<uint64_t>> asking_;  // for streams right now, and who else waits for them
    int lists_ = 0;  // being fetched
    int64_t reload_at_ = 0;  // what was kept before is not good enough
    bool stop_ = false;
    std::shared_ptr<const Catalogs> board_, search_, history_, library_;
    std::shared_ptr<const Discover> discover_;
    std::shared_ptr<const Details> details_;
    std::shared_ptr<const AddonSubtitles> subtitles_;
    std::shared_ptr<const Languages> languages_;
    std::shared_ptr<const Addons> addons_;
    std::shared_ptr<const AddonPage> addon_page_;
    std::shared_ptr<const Account> account_;
    std::shared_ptr<const Server> server_;
    uint32_t version_ = 0;
};

}  // namespace stremio
