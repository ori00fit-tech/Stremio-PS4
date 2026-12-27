// The subtitles of Blu-ray discs: pictures instead of text. Platform independent.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <vector>

namespace player {

struct SubtitlePicture {
    struct Part {
        int x = 0, y = 0, w = 0, h = 0;
        std::vector<uint8_t> pixels;  // numbers of colours
    };
    int width = 0, height = 0;  // of the whole screen that it was made for
    int shape_w = 0, shape_h = 0;  // its shape when the pixels are not square
    std::vector<Part> parts;
    std::array<uint32_t, 256> colors{};  // 0xAARRGGBB
    size_t bytes() const;
};

class PgsDecoder {
public:
    // Takes one packet, with any number of segments. True when what is on the screen
    // changes: `picture` is then the new one, or nothing.
    bool decode(const uint8_t* data, size_t size, std::shared_ptr<const SubtitlePicture>& picture);
    void reset() { *this = {}; }

private:
    struct Object {
        int w = 0, h = 0;
        std::vector<uint8_t> packed;
    };
    struct Place {
        int object = 0, x = 0, y = 0;
        bool cropped = false;
        int cut_x = 0, cut_y = 0, cut_w = 0, cut_h = 0;
    };
    using Palette = std::array<std::array<uint8_t, 4>, 256>;  // Y, Cr, Cb, alpha

    void segment(int type, const uint8_t* data, size_t size);
    std::shared_ptr<const SubtitlePicture> compose() const;

    int width_ = 0, height_ = 0, palette_ = 0;
    bool composed_ = false;
    std::vector<Place> places_;
    std::map<int, Object> objects_;
    std::map<int, Palette> palettes_;
};

}  // namespace player
