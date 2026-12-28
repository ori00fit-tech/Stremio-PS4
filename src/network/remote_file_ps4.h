// Reads a file over HTTPS in ranges, ahead of the reader, over several connections:
// on the console one carried 3.3 Mbit/s and four together 23.4.
#pragma once

#include <orbis/libkernel.h>

#include <atomic>
#include <string>

#include "network/block_cache.h"
#include "network/http_ps4.h"
#include "network/patience.h"
#include "player/byte_source.h"

namespace network {

class RemoteFile : public player::ByteSource {
public:
    struct Stats {
        uint32_t requests = 0, failures = 0, waits = 0;
        uint64_t bytes = 0;
        uint32_t busy_ms = 0;          // time spent in requests
        uint32_t slowest_ms = 0;
        uint32_t longest_wait_ms = 0;  // of a reader
    };

    static constexpr int kConnections = 4;

    // `gathers`: the server first has to get the film itself.
    RemoteFile(ConnectionPool& pool, std::string url, bool gathers = false);
    ~RemoteFile() override;

    // Fetches the first block. On failure last_error() explains. `worked_before`: see
    // opening_limit_ms().
    bool open(bool worked_before);
    uint64_t size() const override { return size_; }
    int32_t read(uint64_t position, uint8_t* out, uint32_t size) override;
    void cancel() override;

    HttpResult last_error() const;
    bool server_busy() const { return busy_; }  // and the reader may have to wait
    Stats stats() const;

private:
    struct Fetcher {
        RemoteFile* file = nullptr;
        std::unique_ptr<RangeConnection> connection;
        OrbisPthread thread = {};
        bool started = false;
    };
    static void* thread_main(void* fetcher);
    void run(RangeConnection& connection);
    void pause(uint32_t ms) const;  // ends early with cancel()

    ConnectionPool& pool_;
    std::string url_;
    const bool gathers_;
    Fetcher fetchers_[kConnections];
    std::atomic<uint64_t> size_{0};
    std::atomic<bool> stop_{false}, busy_{false};

    mutable OrbisPthreadMutex mutex_ = {};  // guards everything below
    OrbisPthreadCond changed_ = {};
    BlockCache cache_;
    Stats stats_;
    HttpResult error_;
    Patience lost_;        // of all fetchers together
    bool probing_ = false;  // one asks a busy server, the others wait
    uint64_t ask_at_ms_ = 0;
    // For a while after a busy server answers again only one asks: all at once would be
    // too many once more.
    uint64_t calm_until_ms_ = 0;
    int asking_ = 0;
    int running_ = 0;      // fetchers that have not given up
    bool failed_ = false;  // all have
};

}  // namespace network
