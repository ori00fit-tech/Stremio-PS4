// Software canvas over a 32-bit XRGB pixel buffer. Platform independent.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "ui/image.h"

namespace ui {

using Color = uint32_t;  // 0xRRGGBB

class Font {
public:
    bool has(uint32_t codepoint) const;
    // Keeps a pointer to `data`; the caller must keep it alive.
    bool load(const std::vector<uint8_t>& data);
    // Has the characters this font lacks; must outlive it.
    void set_fallback(const Font* font) { fallback_ = font; }
    ~Font();
    Font() = default;
    Font(const Font&) = delete;
    Font& operator=(const Font&) = delete;

private:
    friend class Canvas;
    struct Glyph {
        int width = 0, height = 0, xoff = 0, yoff = 0;
        float advance = 0;
        std::vector<uint8_t> coverage;
    };
    const Glyph& glyph(uint32_t codepoint, int size) const;
    // visual_order(), which most words need anew with every drawing. Good until the next call.
    const std::vector<uint32_t>& order(const std::string& line) const;
    mutable std::unordered_map<std::string, std::vector<uint32_t>> orders_;
    void* info_ = nullptr;  // stbtt_fontinfo
    const Font* fallback_ = nullptr;
    mutable std::unordered_map<uint64_t, Glyph> cache_;
};

// `count` pixels between `a` (part 0) and `b` (part 256).
void mix_row(uint32_t* out, const uint32_t* a, const uint32_t* b, int count, uint32_t part);

class Canvas {
public:
    Canvas(uint32_t* pixels, int width, int height, int stride)
        : pixels_(pixels), width_(width), height_(height), stride_(stride), right_(width), bottom_(height) {}

    int width() const { return width_; }
    int height() const { return height_; }
    int stride() const { return stride_; }
    uint32_t* row(int y) { return pixels_ + static_cast<ptrdiff_t>(y) * stride_; }

    // Nothing is drawn outside this rectangle.
    void clip(int x, int y, int w, int h);
    void no_clip() { left_ = top_ = 0, right_ = width_, bottom_ = height_; }

    // Everything but row() and indexed() between `x` and `x` + `w` changes sides, for
    // languages from right to left. Text and pictures are not turned around themselves:
    // they end where they would have begun.
    void mirror(int x, int w) { mirror_ = 2 * x + w; }
    void no_mirror() { mirror_ = -1; }

    void rect(int x, int y, int w, int h, Color color);
    void frame(int x, int y, int w, int h, int thickness, Color color);
    // Mixes `color` over what is there; from `alpha` at the top or left to `end`
    // (0-255) at the other side.
    void shade(int x, int y, int w, int h, Color color, int alpha, int end, bool sideways = false);
    void shade(int x, int y, int w, int h, Color color, int alpha) { shade(x, y, w, h, color, alpha, alpha); }
    void image(int x, int y, const Image& image);
    // With round corners, and as large as `w` x `h`.
    void image(int x, int y, int w, int h, const Image& image, int radius);
    // A rectangle with round corners, or only its edge. `alpha`: 256 covers all.
    void round(int x, int y, int w, int h, int radius, Color color, int alpha = 256, int edge = 0);
    // Draws w x h numbers of colours (0xAARRGGBB) over what is there, as large as to_w x to_h.
    void indexed(int x, int y, int to_w, int to_h, const uint8_t* pixels, int w, int h, const uint32_t* colors);
    // `color` where 255, what is there where 0.
    void cover(int x, int y, const uint8_t* cover, int w, int h, Color color);
    // `y` is the baseline. Returns the x position after the text. Text that
    // would pass `max_x` is cut off with "...".
    int text(const Font& font, int x, int y, int size, Color color,
             const std::string& utf8, int max_x = 1 << 30);
    static int measure(const Font& font, int size, const std::string& utf8);
    // Breaks at spaces and line ends into lines of at most `width`. What does not fit
    // into `max_lines` ends with "...".
    static std::vector<std::string> wrap(const Font& font, int size, const std::string& utf8, int width,
                                         size_t max_lines = 100);

private:
    uint32_t* pixels_;
    int width_, height_, stride_;
    int side(int x, int w) const { return mirror_ < 0 ? x : mirror_ - x - w; }
    void span(int y, float from, float to, Color color, uint32_t alpha);
    int left_ = 0, top_ = 0, right_, bottom_;
    int mirror_ = -1;  // left and right edge together
};

}  // namespace ui
