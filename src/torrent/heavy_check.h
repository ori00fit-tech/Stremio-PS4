// Whether this device keeps up with a torrent as heavy as a good 1080p film: both sides
// are in here, nothing touches the internet.
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

#include "torrent/torrent.h"

namespace torrent {

struct HeavyResult {
    std::string error;           // "" when it kept up
    uint32_t first_ms = 0;       // to the first bytes
    uint32_t jump_ms = 0;        // to those after a jump
    uint32_t waited_ms = 0;      // while it was watched, beyond the first moments
    Stats stats;                 // of the engine
};
constexpr double kHeavyFilm = 1.5e6, kHeavyLine = 2.4e6;  // bytes a second

// `memory`: for the film. About 25 s. `tell` is called often; false ends it.
HeavyResult check_heavy(uint64_t memory, const std::function<bool(const Stats&)>& tell);

}  // namespace torrent
