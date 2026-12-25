// Pictures for the screens. Platform independent.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ui {

struct Image {
    int width = 0, height = 0;
    std::vector<uint32_t> pixels;  // 0xFFRRGGBB, without gaps
};

// Decodes a JPEG, PNG or WebP and fills `width` x `height` with it, cutting off what is too
// much at two sides.
bool decode_image(const std::string& file, int width, int height, Image& out);

}  // namespace ui
