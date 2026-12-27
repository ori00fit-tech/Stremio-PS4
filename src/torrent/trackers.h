// Asks the trackers of a torrent who shares it, again and again, on threads of its own.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "platform/threads.h"
#include "torrent/sha1.h"

namespace torrent {

struct Address {
    uint32_t host = 0;  // host byte order
    uint16_t port = 0;
};

// For trackers with http:// or https://. One for each thread.
class Fetcher {
public:
    virtual ~Fetcher() = default;
    virtual bool fetch(const std::string& url, std::string& body) = 0;
    virtual void cancel() = 0;  // from another thread, also what comes later
};
using FetcherFactory = std::function<std::unique_ptr<Fetcher>()>;

class Trackers {
public:
    using Found = std::function<void(const std::vector<Address>&)>;  // on any thread

    ~Trackers() { stop(); }
    // `urls` may begin with "tracker:", as Stremio writes them; others than trackers are
    // left out. `lonely`: whether nobody is connected, then it asks more often.
    void start(const Hash& hash, const std::string& peer_id, const std::vector<std::string>& urls, FetcherFactory fetchers,
               Found found, std::function<bool()> lonely);
    void stop();
    void ask_to_stop();  // does not wait
    bool over() const { return running_ == 0; }
    int count() const { return static_cast<int>(trackers_.size()); }
    int answered() const { return answered_; }

private:
    static constexpr int kThreads = 6;
    static constexpr size_t kMost = 24;
    struct Tracker {
        std::string url;
        uint64_t next_us = 0;
        uint32_t failures = 0;
        bool busy = false, answered = false;
    };
    void run(Fetcher* fetcher);
    bool ask(const std::string& url, Fetcher* fetcher, std::vector<Address>& peers, uint32_t& interval);
    bool ask_udp(const std::string& url, std::vector<Address>& peers, uint32_t& interval);
    int64_t exchange(int socket, const std::string& question, std::string& answer);

    Hash hash_ = {};
    std::string peer_id_;
    Found found_;
    std::function<bool()> lonely_;
    std::atomic<bool> stopped_{false};
    std::atomic<int> answered_{0}, running_{0};
    platform::Mutex mutex_{"trackers"};  // guards the list
    std::vector<Tracker> trackers_;
    std::vector<std::unique_ptr<Fetcher>> fetchers_;
    platform::Thread threads_[kThreads];
};

// Six bytes each: address and port.
void read_peers(const char* data, size_t size, std::vector<Address>& out);
bool parse_answer(const std::string& body, std::vector<Address>& peers, uint32_t& interval);

}  // namespace torrent
