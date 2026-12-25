// The small part of HTTP/1.1 the local relay speaks. Platform independent.
#pragma once

#include <cstdint>
#include <string>

namespace network {

struct RelayRequest {
    bool head = false;   // HEAD: headers only
    std::string path;    // without the leading '/', query included
    bool ranged = false;
    uint64_t first = 0, last = UINT64_MAX;  // inclusive
    bool close = false;  // the client wants no further requests
};

// Parses a complete request head (up to the empty line). False when it is not a
// plain GET or HEAD of a path below the root.
bool parse_relay_request(const std::string& head, RelayRequest& request);

// The answer for `request` to a file of `total` bytes. Limits request.last to the
// file; status 416 when nothing is left to send.
std::string relay_response_head(RelayRequest& request, uint64_t total, int& status);

}  // namespace network
