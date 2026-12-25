// Blocking HTTPS GET through libSceHttp. TLS certificates are verified.
#pragma once

#include <cstdint>
#include <string>

#include "network/http_error.h"

namespace network {

struct HttpResult {
    bool ok = false;           // a complete response arrived (any HTTP status)
    int status = 0;            // HTTP status code
    std::string body;
    const char* step = "";     // failing call when !ok
    int error = 0;             // its return code
    int ssl_error = 0;         // from sceHttpsGetSslError
    uint32_t ssl_detail = 0;
    int net_error = 0;         // from sceHttpGetLastErrno
    uint32_t milliseconds = 0;
    Cause cause() const { return ok ? Cause::None : classify(error, ssl_error, ssl_detail); }
};

class HttpClient {
public:
    int init();  // 0 or the error code
    const char* failed_step() const { return step_; }
    HttpResult get(const std::string& url, size_t max_bytes = 4 * 1024 * 1024);

private:
    int context_ = -1;
    const char* step_ = "";
};

}  // namespace network
