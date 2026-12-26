// The one thing we need from an HEVC stream that FFmpeg leaves to its decoder.
#pragma once

#include <cstddef>
#include <cstdint>

namespace player {

// Transfer characteristics (ITU-T H.273: 16 is PQ, 18 is HLG) from the codec data of a
// file: an "hvcC" record or start codes. 2, "unspecified", when it does not say.
int hevc_transfer(const uint8_t* data, size_t size);

}  // namespace player
