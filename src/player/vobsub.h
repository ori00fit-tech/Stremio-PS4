// The subtitles of DVDs: pictures of four colours. Platform independent.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "player/pgs.h"

namespace player {

class VobsubDecoder {
public:
    // `header`: the text of the .idx file, kept with the track. The other numbers are of the
    // film: `wide` when it is shown wider than 4:3.
    void open(const std::string& header, int width, int height, bool wide);

    // One whole packet. False when there is nothing in it to be shown.
    // The times count from that of the packet; `end_us` is -1 when it does not say.
    bool decode(const uint8_t* data, size_t size, std::shared_ptr<const SubtitlePicture>& picture, int64_t& start_us,
                int64_t& end_us) const;

private:
    int width_ = 720, height_ = 576;
    bool wide_ = true, has_colors_ = false;
    std::array<uint32_t, 16> colors_{};  // 0xRRGGBB
};

}  // namespace player
