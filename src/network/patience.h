// How long to go on after a failed request. Platform independent.
#pragma once

#include <algorithm>
#include <cstdint>

#include "network/http_error.h"

namespace network {

// Whether the same request may work a little later: no answer, an answer cut off,
// or a server that is busy. `error` is the result of the failing call, 0 when the
// answer itself was not acceptable.
inline bool may_pass(int status, int error, Cause cause) {
    if (status == 0) return cause != Cause::Certificate;
    if (status / 100 == 2) return error < 0;
    return status == 408 || status == 429 || status >= 500;
}

// The server is there but answers later. Some close for a minute after too many requests.
inline bool is_busy(int status) { return status == 429 || status == 503; }

constexpr uint32_t kLostNetworkMs = 60 * 1000, kBusyServerMs = 100 * 1000;
// No answer from anybody. A router that starts again takes a few minutes, and whoever does
// not want to wait can leave.
constexpr uint32_t kNoNetworkMs = 300 * 1000;
// A streaming server answers once others have sent it that part of the film.
constexpr uint32_t kGatheringMs = 180 * 1000;

// For how long a busy server is left alone. It may open earlier than it says, so it is
// asked now and then.
inline uint32_t busy_pause_ms(uint32_t retry_after) { return std::clamp(retry_after, 3u, 10u) * 1000; }

// For how long opening an address is tried. A wrong address should be reported soon,
// but once the film has played the network is known to work and worth waiting for.
inline uint32_t opening_limit_ms(bool worked_before, int status, bool gathers = false) {
    return gathers ? kGatheringMs : is_busy(status) ? kBusyServerMs : worked_before ? (status == 0 ? kNoNetworkMs : kLostNetworkMs) : status == 0 ? 10 * 1000 : 40 * 1000;
}

// Counts failures in a row.
class Patience {
public:
    // Time to wait before the next try. None at first: a connection that was kept
    // open may simply have ended.
    uint32_t failed(uint64_t now_ms) {
        if (failures_++ == 0) since_ms_ = now_ms;
        return failures_ == 1 ? 0 : std::min<uint32_t>(500u << std::min(failures_ - 2, 3u), 4000);
    }
    void worked() { failures_ = 0; }
    bool failing() const { return failures_ > 0; }
    uint64_t failing_ms(uint64_t now_ms) const { return failures_ > 0 ? now_ms - since_ms_ : 0; }

private:
    uint32_t failures_ = 0;
    uint64_t since_ms_ = 0;
};

}  // namespace network
