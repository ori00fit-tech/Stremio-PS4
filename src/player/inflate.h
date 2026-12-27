// Unpacks the subtitles that MKV files keep compressed. Our FFmpeg has no zlib.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace player {

// False when `data` is not a whole, undamaged zlib stream (RFC 1950) of at most `most` bytes.
bool zlib_unpack(const uint8_t* data, size_t size, std::vector<uint8_t>& out, size_t most = 8 << 20);

}  // namespace player
