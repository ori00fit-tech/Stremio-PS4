// Plain HTTP server on 127.0.0.1 for system libraries that cannot open https://
// themselves. It fetches from one HTTPS address with certificates verified; only
// this console can connect, and only files below that address are served.
#pragma once

#include <orbis/libkernel.h>

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "network/http_ps4.h"

namespace network {

class Relay {
public:
    struct Stats {
        uint32_t connections, requests, failures;
        uint64_t bytes;
        int last_status;  // of the server, for the last failure
        int last_error;
    };

    // `base` is an https:// address ending in '/'.
    Relay(HttpClient& client, std::string base) : client_(client), base_(std::move(base)) {}
    ~Relay() { stop(); }
    Relay(const Relay&) = delete;
    Relay& operator=(const Relay&) = delete;

    int start();  // 0 or the error code; failed_step() names the call
    void stop();
    const char* failed_step() const { return step_; }
    std::string address() const;  // "http://127.0.0.1:<port>/"
    Stats stats() const;

private:
    // The player loads the playlist, video and sound over several connections.
    static constexpr int kWorkers = 4;
    struct Worker {
        explicit Worker(HttpClient& client) : upstream(client) {}
        Relay* relay = nullptr;
        RangeConnection upstream;
        std::string url;
        std::vector<uint8_t> block;
    };
    static void* thread_main(void* worker);
    void run(Worker& worker);
    void serve(Worker& worker, int socket);
    bool answer(Worker& worker, int socket, const std::string& head, bool& keep);
    bool fetch(Worker& worker, uint64_t first, uint64_t last, uint32_t& received, uint64_t& total);
    bool send_all(int socket, const void* data, size_t size);

    HttpClient& client_;
    std::string base_;
    const char* step_ = "";
    int listener_ = -1;
    uint16_t port_ = 0;
    std::atomic<bool> stop_{false};
    std::unique_ptr<Worker> workers_[kWorkers];
    OrbisPthread threads_[kWorkers] = {};
    int running_ = 0;
    std::atomic<uint32_t> connections_{0}, requests_{0}, failures_{0};
    std::atomic<uint64_t> bytes_{0};
    std::atomic<int> last_status_{0}, last_error_{0};
};

}  // namespace network
