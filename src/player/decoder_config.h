// What to ask the console's video decoder for. Platform independent.
#pragma once

#include <cstdint>
#include <vector>

#include "player/demuxer.h"

namespace player {

struct DecoderLimits {
    uint32_t profile, level;
};

// Settings to try, best first. Memory is always reserved for 1920x1088, and the
// decoder refuses that (0x811D0200) for a level whose pictures are smaller. The
// values are limits, not a description of the film, so a higher one serves too.
inline std::vector<DecoderLimits> decoder_limits(VideoCodec codec, uint32_t profile, uint32_t level) {
    const bool h264 = codec == VideoCodec::H264;
    const uint32_t full_hd = h264 ? 40 : 120;  // the lowest level with 1920x1088, proven on the console
    // High includes the tools of Main and of what is used of Baseline.
    const DecoderLimits proven{h264 ? 100 : profile, full_hd};
    if (level <= full_hd) return {proven};
    return {{h264 ? 100 : profile, level}, proven};
}

}  // namespace player
