// Software canvas over a 32-bit XRGB pixel buffer. Platform independent.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ui {

using Color = uint32_t;  // 0xRRGGBB

class Font {
public:
    // Keeps a pointer to `data`; the caller must keep it alive.
    bool load(const std::vector<uint8_t>& data);
    ~Font();
    Font() = default;
    Font(const Font&) = delete;
    Font& operator=(const Font&) = delete;

private:
    friend class Canvas;
    struct Glyph {
        uint32_t codepoint;
        int size;
        int width, height, xoff, yoff;
        float advance;
        std::vector<uint8_t> coverage;
    };
    const Glyph* glyph(uint32_t codepoint, int size) const;
    void* info_ = nullptr;  // stbtt_fontinfo
    mutable std::vector<Glyph*> cache_;
};

class Canvas {
public:
    Canvas(uint32_t* pixels, int width, int height, int stride)
        : pixels_(pixels), width_(width), height_(height), stride_(stride) {}

    int width() const { return width_; }
    int height() const { return height_; }
    int stride() const { return stride_; }
    uint32_t* row(int y) { return pixels_ + static_cast<ptrdiff_t>(y) * stride_; }

    void rect(int x, int y, int w, int h, Color color);
    // `y` is the baseline. Returns the x position after the text. Text that
    // would pass `max_x` is cut off with "...".
    int text(const Font& font, int x, int y, int size, Color color,
             const std::string& utf8, int max_x = 1 << 30);
    static int measure(const Font& font, int size, const std::string& utf8);

private:
    uint32_t* pixels_;
    int width_, height_, stride_;
};

}  // namespace ui
