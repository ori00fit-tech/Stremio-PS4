// Blocking HTTPS GET through libSceHttp. TLS certificates are verified.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <orbis/libkernel.h>

#include "network/http_error.h"
#include "platform/threads.h"

namespace network {

struct HttpResult {
    bool ok = false;           // a complete response arrived (any HTTP status)
    int status = 0;            // HTTP status code
    std::string body;
    std::string location;      // of a redirect; none is followed here
    const char* step = "";     // failing call when !ok
    int error = 0;             // its return code
    int ssl_error = 0;         // from sceHttpsGetSslError
    uint32_t ssl_detail = 0;
    int net_error = 0;         // from sceHttpGetLastErrno
    uint32_t milliseconds = 0;
    uint32_t retry_after = 0;  // seconds, from a busy server
    Cause cause() const { return ok ? Cause::None : classify(error, ssl_error, ssl_detail); }
};

// A lost DNS packet is only sent again after the timeout. With 15 s the console once
// needed 15.1 s for a name that otherwise takes 0.1 s.
constexpr uint32_t kResolveTimeoutUs = 1500 * 1000;
constexpr int kResolveRetries = 6;

// Lets another thread end the requests of one owner, now and until reset().
class Canceller {
public:
    void cancel();
    void reset() { cancelled_ = false; }
    bool cancelled() const { return cancelled_; }
    // Around a request. False: it must not be sent.
    bool begin(int request) {
        request_ = request;
        return !cancelled_;
    }
    void end() { request_ = -1; }

private:
    std::atomic<int> request_{-1};
    std::atomic<bool> cancelled_{false};
};

class HttpClient {
public:
    int init();  // 0 or the error code; from any thread
    const char* failed_step() const { return step_; }
    // Request settings with certificate checks on, or an error with `step` set.
    int create_template(const char*& step);
    HttpResult get(const std::string& url, size_t max_bytes = 4 * 1024 * 1024, Canceller* canceller = nullptr);

private:
    platform::Mutex mutex_{"http"};
    std::atomic<int> context_{-1};
    const char* step_ = "";
};

// The text of the headers of an answer, "" on failure.
std::string response_headers(int request);

// One kept-alive connection for reading parts of a file. Used by one thread at
// a time, except abort().
class RangeConnection {
public:
    explicit RangeConnection(HttpClient& client) : client_(client) {}
    ~RangeConnection() { close(); }
    RangeConnection(const RangeConnection&) = delete;
    RangeConnection& operator=(const RangeConnection&) = delete;

    // Prepares requests to `url`; the network is first used by get(). Keeps a
    // connection to the same server.
    HttpResult open(const std::string& url);
    void close();
    // Reads bytes first..last into `out`. `total` is the size of the whole file.
    HttpResult get(uint64_t first, uint64_t last, uint8_t* out, uint32_t& received,
                   uint64_t& total);
    // The same step by step. After a successful begin(), read() gives the next bytes:
    // fewer than `size` only at the end or on failure. end() is always due; when not
    // everything was read, close() has to follow.
    HttpResult begin(uint64_t first, uint64_t last, uint64_t& total);
    HttpResult read(uint8_t* out, uint32_t size, uint32_t& received);
    void end();
    // From any thread: ends a running get() early and refuses later ones until reset().
    void abort() { canceller_.cancel(); }
    void reset() { canceller_.reset(); }

private:
    HttpClient& client_;
    std::string url_;
    int template_ = -1, connection_ = -1;
    int id_ = -1;  // the request between begin() and end()
    uint64_t started_ = 0;
    HttpResult answer_;
    Canceller canceller_;
};

// Connections waiting to be used again, so that the parts of a stream do not each
// start with a new TLS handshake. Thread-safe.
class ConnectionPool {
public:
    explicit ConnectionPool(HttpClient& client);
    ~ConnectionPool();
    ConnectionPool(const ConnectionPool&) = delete;
    ConnectionPool& operator=(const ConnectionPool&) = delete;

    std::unique_ptr<RangeConnection> take();
    void give(std::unique_ptr<RangeConnection> connection);

private:
    HttpClient& client_;
    OrbisPthreadMutex mutex_ = {};
    std::vector<std::unique_ptr<RangeConnection>> idle_;
};

}  // namespace network
