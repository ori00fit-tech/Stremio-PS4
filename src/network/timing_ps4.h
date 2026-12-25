// Measures each part of reaching a server on its own.
#pragma once

#include <cstdint>
#include <string>

namespace network {

struct HostTiming {
    const char* failed_step = nullptr;  // nullptr when everything worked
    int error = 0;
    uint32_t dns_ms = 0, dns_again_ms = 0;  // name lookup, twice in a row
    uint32_t connect_ms = 0;                // TCP to port 443
};

HostTiming measure_host(const char* host);

}  // namespace network
