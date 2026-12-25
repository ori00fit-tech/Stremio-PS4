// Just enough H.264 and HEVC parsing to feed a decoder. Platform independent.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace player {

struct Range {
    size_t offset, size;
};

// Splits an Annex B stream into pictures. Every picture must start with an
// access unit delimiter.
std::vector<Range> split_access_units(const uint8_t* data, size_t size, bool hevc = false);

// Profile and level from the first sequence parameter set.
bool find_profile(const uint8_t* data, size_t size, uint32_t& profile, uint32_t& level);

// Adler-32 with a start value of 0, as FFmpeg's framecrc prints it.
uint32_t adler32(uint32_t sum, const uint8_t* data, size_t size);

}  // namespace player
