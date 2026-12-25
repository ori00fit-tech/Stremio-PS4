#include "ui/canvas.h"

#include <algorithm>
#include <cmath>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "stb/stb_truetype.h"
#pragma GCC diagnostic pop

namespace ui {
namespace {

// Decodes one code point and advances `i`. Malformed input yields U+FFFD.
uint32_t next_codepoint(const std::string& s, size_t& i) {
    const auto byte = [&](size_t k) { return static_cast<uint8_t>(s[k]); };
    const uint8_t lead = byte(i++);
    if (lead < 0x80) return lead;
    int extra = lead >= 0xF0 && lead < 0xF8 ? 3 : lead >= 0xE0 && lead < 0xF0 ? 2
              : lead >= 0xC2 && lead < 0xE0 ? 1 : 0;
    if (extra == 0) return 0xFFFD;
    uint32_t cp = lead & (0x3F >> extra);
    for (; extra > 0; --extra) {
        if (i >= s.size() || (byte(i) & 0xC0) != 0x80) return 0xFFFD;
        cp = (cp << 6) | (byte(i++) & 0x3F);
    }
    return cp;
}

uint32_t blend(uint32_t dst, uint32_t src, uint32_t alpha) {
    const uint32_t inv = 255 - alpha;
    const auto mix = [&](int shift) {
        const uint32_t v = ((src >> shift) & 0xFF) * alpha + ((dst >> shift) & 0xFF) * inv;
        return ((v + 127) / 255) << shift;
    };
    return 0xFF000000u | mix(16) | mix(8) | mix(0);
}

}  // namespace

bool Font::load(const std::vector<uint8_t>& data) {
    if (data.empty()) return false;
    const int offset = stbtt_GetFontOffsetForIndex(data.data(), 0);
    if (offset < 0) return false;
    auto* info = new stbtt_fontinfo;
    if (!stbtt_InitFont(info, data.data(), offset)) {
        delete info;
        return false;
    }
    delete static_cast<stbtt_fontinfo*>(info_);
    info_ = info;
    return true;
}

Font::~Font() {
    for (Glyph* g : cache_) delete g;
    delete static_cast<stbtt_fontinfo*>(info_);
}

const Font::Glyph* Font::glyph(uint32_t cp, int size) const {
    for (const Glyph* g : cache_)
        if (g->codepoint == cp && g->size == size) return g;

    const auto* info = static_cast<const stbtt_fontinfo*>(info_);
    const float scale = stbtt_ScaleForPixelHeight(info, static_cast<float>(size));
    int advance = 0, bearing = 0;
    stbtt_GetCodepointHMetrics(info, static_cast<int>(cp), &advance, &bearing);

    auto* g = new Glyph{};
    g->codepoint = cp;
    g->size = size;
    g->advance = static_cast<float>(advance) * scale;
    uint8_t* bitmap = stbtt_GetCodepointBitmap(info, scale, scale, static_cast<int>(cp),
                                               &g->width, &g->height, &g->xoff, &g->yoff);
    if (bitmap) {
        g->coverage.assign(bitmap, bitmap + static_cast<size_t>(g->width) * g->height);
        stbtt_FreeBitmap(bitmap, nullptr);
    } else {
        g->width = g->height = 0;
    }
    cache_.push_back(g);
    return g;
}

void Canvas::rect(int x, int y, int w, int h, Color color) {
    const int x0 = std::max(x, 0), x1 = std::min(x + w, width_);
    const int y0 = std::max(y, 0), y1 = std::min(y + h, height_);
    if (x0 >= x1) return;
    for (int yy = y0; yy < y1; ++yy)
        std::fill(row(yy) + x0, row(yy) + x1, 0xFF000000u | color);
}

int Canvas::measure(const Font& font, int size, const std::string& s) {
    if (!font.info_) return 0;
    float w = 0;
    for (size_t i = 0; i < s.size();) w += font.glyph(next_codepoint(s, i), size)->advance;
    return static_cast<int>(std::lround(w));
}

int Canvas::text(const Font& font, int x, int y, int size, Color color,
                 const std::string& s, int max_x) {
    if (!font.info_) return x;
    const bool cut = x + measure(font, size, s) > max_x;
    const int limit = cut ? max_x - measure(font, size, "...") : max_x;

    float pen = static_cast<float>(x);
    const auto draw = [&](uint32_t cp) {
        const Font::Glyph* g = font.glyph(cp, size);
        const int gx = static_cast<int>(std::lround(pen)) + g->xoff;
        const int gy = y + g->yoff;
        for (int yy = std::max(0, -gy); yy < g->height && gy + yy < height_; ++yy) {
            uint32_t* out = row(gy + yy);
            const uint8_t* in = &g->coverage[static_cast<size_t>(yy) * g->width];
            for (int xx = std::max(0, -gx); xx < g->width && gx + xx < width_; ++xx)
                if (in[xx]) out[gx + xx] = blend(out[gx + xx], color, in[xx]);
        }
        pen += g->advance;
    };
    for (size_t i = 0; i < s.size();) {
        const uint32_t cp = next_codepoint(s, i);
        if (cut && pen + font.glyph(cp, size)->advance > static_cast<float>(limit)) {
            for (int k = 0; k < 3; ++k) draw('.');
            break;
        }
        draw(cp);
    }
    return static_cast<int>(std::lround(pen));
}

}  // namespace ui
