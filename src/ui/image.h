// Pictures for the screens. Platform independent.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ui {

struct Image {
    int width = 0, height = 0;
    std::vector<uint32_t> pixels;  // 0xFFRRGGBB, without gaps
    bool clear = false;  // 0xAARRGGBB then, the colours already as strong as they cover
};

// Decodes a JPEG, PNG or WebP and fills `width` x `height` with it, cutting off what is too
// much at two sides.
bool decode_image(const std::string& file, int width, int height, Image& out);

// The name of a film as a picture one can see through: as large as fits into `width` x
// `height`, without the empty edge. One that cannot be read on a dark page comes out empty.
bool decode_logo(const std::string& file, int width, int height, Image& out);

}  // namespace ui
