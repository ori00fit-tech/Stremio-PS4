// Reads a file over HTTPS in ranges, ahead of the reader, on its own thread.
#pragma once

#include <orbis/libkernel.h>

#include <atomic>
#include <string>

#include "network/block_cache.h"
#include "network/http_ps4.h"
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

    RemoteFile(HttpClient& client, std::string url);
    ~RemoteFile() override;

    // Fetches the first block. On failure last_error() explains.
    bool open();
    uint64_t size() const override { return size_; }
    int32_t read(uint64_t position, uint8_t* out, uint32_t size) override;
    void cancel() override;

    // Valid after open() failed or once the thread has ended.
    const HttpResult& last_error() const { return error_; }
    Stats stats() const;

private:
    static void* thread_main(void* self);
    void run();

    std::string url_;
    RangeConnection connection_;
    std::atomic<uint64_t> size_{0};
    std::atomic<bool> stop_{false};
    OrbisPthread thread_ = {};
    bool running_ = false;

    mutable OrbisPthreadMutex mutex_ = {};  // guards everything below
    OrbisPthreadCond changed_ = {};
    BlockCache cache_;
    Stats stats_;
    HttpResult error_;
    bool failed_ = false;
};

}  // namespace network
