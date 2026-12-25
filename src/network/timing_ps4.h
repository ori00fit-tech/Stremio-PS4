// Measures each part of reaching a server on its own.
#pragma once

#include <cstdint>
#include <string>

#include "network/http_ps4.h"

namespace network {

struct HostTiming {
    const char* failed_step = nullptr;  // nullptr when everything worked
    int error = 0;
    uint32_t dns_ms = 0, dns_again_ms = 0;  // name lookup, twice in a row
    uint32_t connect_ms = 0;                // TCP to port 443
};

HostTiming measure_host(const char* host);

struct Speed {
    uint64_t bytes = 0;
    uint32_t milliseconds = 0;
    int failures = 0;
};

// Fetches the first 4 MB of `url` over each of up to 4 connections at once.
Speed measure_speed(HttpClient& client, const std::string& url, int connections);

}  // namespace network
