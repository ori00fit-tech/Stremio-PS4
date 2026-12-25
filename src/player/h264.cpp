#include "player/h264.h"

#include <algorithm>

namespace player {
namespace {

// Finds the next 00 00 01 at or after `at`; returns size when there is none.
size_t start_code(const uint8_t* d, size_t size, size_t at) {
    for (; at + 3 <= size; ++at)
        if (d[at] == 0 && d[at + 1] == 0 && d[at + 2] == 1) return at;
    return size;
}

}  // namespace

std::vector<Range> split_access_units(const uint8_t* d, size_t size, bool hevc) {
    std::vector<Range> units;
    for (size_t at = start_code(d, size, 0); at < size; at = start_code(d, size, at + 3)) {
        if (at + 3 >= size) continue;
        if (hevc ? (d[at + 3] >> 1 & 0x3F) != 35 : (d[at + 3] & 0x1F) != 9) continue;
        const size_t begin = at > 0 && d[at - 1] == 0 ? at - 1 : at;  // four-byte start code
        if (!units.empty()) units.back().size = begin - units.back().offset;
        units.push_back({begin, size - begin});
    }
    return units;
}

bool find_profile(const uint8_t* d, size_t size, uint32_t& profile, uint32_t& level) {
    for (size_t at = start_code(d, size, 0); at + 6 < size; at = start_code(d, size, at + 3))
        if ((d[at + 3] & 0x1F) == 7) {
            profile = d[at + 4];
            level = d[at + 6];
            return true;
        }
    return false;
}

uint32_t adler32(uint32_t sum, const uint8_t* data, size_t size) {
    uint32_t a = sum & 0xFFFF, b = sum >> 16;
    while (size > 0) {
        size_t n = std::min<size_t>(size, 5552);  // most bytes before b can overflow
        size -= n;
        for (; n > 0; --n) {
            a += *data++;
            b += a;
        }
        a %= 65521;
        b %= 65521;
    }
    return b << 16 | a;
}

}  // namespace player
