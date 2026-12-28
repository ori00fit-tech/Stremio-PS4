#include "ui/canvas.h"

#include <emmintrin.h>

#include <algorithm>
#include <cmath>

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "stb/stb_truetype.h"
#pragma GCC diagnostic pop
#include "ui/arabic.h"
#include "ui/utf8.h"

namespace ui {
namespace {

uint32_t blend(uint32_t dst, uint32_t src, uint32_t alpha) {
    const uint32_t inv = 255 - alpha;
    const auto mix = [&](int shift) {
        const uint32_t v = ((src >> shift) & 0xFF) * alpha + ((dst >> shift) & 0xFF) * inv;
        return ((v + 127) / 255) << shift;
    };
    return 0xFF000000u | mix(16) | mix(8) | mix(0);
}

// One strength for all of them. Whole pages are dimmed this way with every drawing.
void shade_row(uint32_t* out, int count, uint32_t color, uint32_t k) {
    const __m128i zero = _mm_setzero_si128(), solid = _mm_set1_epi32(static_cast<int>(0xFF000000u));
    const __m128i keep = _mm_set1_epi16(static_cast<short>(256 - k));
    const __m128i add = _mm_mullo_epi16(_mm_unpacklo_epi8(_mm_set1_epi32(static_cast<int>(color)), zero),
                                        _mm_set1_epi16(static_cast<short>(k)));
    const auto mix = [&](__m128i pixels) {  // two of them, 16 bits a channel: at most 255 * 256
        return _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(pixels, keep), add), 8);
    };
    int x = 0;
    for (; x + 4 <= count; x += 4) {
        auto* at = reinterpret_cast<__m128i*>(out + x);
        const __m128i p = _mm_loadu_si128(at);
        _mm_storeu_si128(at, _mm_or_si128(_mm_packus_epi16(mix(_mm_unpacklo_epi8(p, zero)), mix(_mm_unpackhi_epi8(p, zero))), solid));
    }
    for (; x < count; ++x) {
        const __m128i p = _mm_unpacklo_epi8(_mm_cvtsi32_si128(static_cast<int>(out[x])), zero);
        out[x] = 0xFF000000u | static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_packus_epi16(mix(p), zero)));
    }
}

}  // namespace

// By hand: the compiler of the console makes it three times as slow.
void mix_row(uint32_t* out, const uint32_t* a, const uint32_t* b, int count, uint32_t part) {
    const __m128i zero = _mm_setzero_si128(), solid = _mm_set1_epi32(static_cast<int>(0xFF000000u));
    const __m128i to = _mm_set1_epi16(static_cast<short>(part)), from = _mm_set1_epi16(static_cast<short>(256 - part));
    const auto mix = [&](__m128i p, __m128i q) { return _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(p, from), _mm_mullo_epi16(q, to)), 8); };
    int x = 0;
    for (; x + 4 <= count; x += 4) {
        const __m128i p = _mm_loadu_si128(reinterpret_cast<const __m128i*>(a + x)), q = _mm_loadu_si128(reinterpret_cast<const __m128i*>(b + x));
        const __m128i low = mix(_mm_unpacklo_epi8(p, zero), _mm_unpacklo_epi8(q, zero)), high = mix(_mm_unpackhi_epi8(p, zero), _mm_unpackhi_epi8(q, zero));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + x), _mm_or_si128(_mm_packus_epi16(low, high), solid));
    }
    for (; x < count; ++x) {
        const __m128i p = _mm_unpacklo_epi8(_mm_cvtsi32_si128(static_cast<int>(a[x])), zero), q = _mm_unpacklo_epi8(_mm_cvtsi32_si128(static_cast<int>(b[x])), zero);
        out[x] = 0xFF000000u | static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_packus_epi16(mix(p, q), zero)));
    }
}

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

Font::~Font() { delete static_cast<stbtt_fontinfo*>(info_); }

bool Font::has(uint32_t cp) const {
    return info_ && stbtt_FindGlyphIndex(static_cast<const stbtt_fontinfo*>(info_), static_cast<int>(cp)) != 0;
}

const Font::Glyph& Font::glyph(uint32_t cp, int size) const {
    const auto [at, fresh] = cache_.try_emplace(uint64_t{cp} << 32 | static_cast<uint32_t>(size));
    Glyph& g = at->second;
    if (!fresh) return g;
    const Font& from = !has(cp) && fallback_ && fallback_->has(cp) ? *fallback_ : *this;
    const auto* info = static_cast<const stbtt_fontinfo*>(from.info_);
    const float scale = stbtt_ScaleForPixelHeight(info, static_cast<float>(size));
    int advance = 0, bearing = 0;
    stbtt_GetCodepointHMetrics(info, static_cast<int>(cp), &advance, &bearing);
    g.advance = static_cast<float>(advance) * scale;
    uint8_t* bitmap = stbtt_GetCodepointBitmap(info, scale, scale, static_cast<int>(cp),
                                               &g.width, &g.height, &g.xoff, &g.yoff);
    if (bitmap) {
        g.coverage.assign(bitmap, bitmap + static_cast<size_t>(g.width) * g.height);
        stbtt_FreeBitmap(bitmap, nullptr);
    } else {
        g.width = g.height = 0;
    }
    return g;
}

void Canvas::clip(int x, int y, int w, int h) {
    x = side(x, w);
    left_ = std::max(x, 0);
    top_ = std::max(y, 0);
    right_ = std::min(x + w, width_);
    bottom_ = std::min(y + h, height_);
}

void Canvas::rect(int x, int y, int w, int h, Color color) {
    x = side(x, w);
    const int x0 = std::max(x, left_), x1 = std::min(x + w, right_);
    const int y0 = std::max(y, top_), y1 = std::min(y + h, bottom_);
    if (x0 >= x1) return;
    for (int yy = y0; yy < y1; ++yy)
        std::fill(row(yy) + x0, row(yy) + x1, 0xFF000000u | color);
}

void Canvas::frame(int x, int y, int w, int h, int t, Color color) {
    rect(x, y, w, t, color);
    rect(x, y + h - t, w, t, color);
    rect(x, y + t, t, h - 2 * t, color);
    rect(x + w - t, y + t, t, h - 2 * t, color);
}

void Canvas::shade(int x, int y, int w, int h, Color color, int alpha, int end, bool sideways) {
    x = side(x, w);
    if (sideways && mirror_ >= 0) std::swap(alpha, end);
    const int x0 = std::max(x, left_), x1 = std::min(x + w, right_);
    const int y0 = std::max(y, top_), y1 = std::min(y + h, bottom_);
    const int length = std::max(1, (sideways ? w : h) - 1);
    const auto at = [&](int i) { return static_cast<uint32_t>(alpha + (end - alpha) * i / length); };
    if (x0 >= x1) return;
    for (int yy = y0; yy < y1; ++yy) {
        uint32_t* out = row(yy);
        if (!sideways || alpha == end) {
            shade_row(out + x0, x1 - x0, color, sideways ? static_cast<uint32_t>(alpha) : at(yy - y));
            continue;
        }
        for (int xx = x0; xx < x1; ++xx) {
            const uint32_t k = at(xx - x), inv = 256 - k;
            const uint32_t d = out[xx];
            // Two channels at once; 256 steps are exact enough here.
            const uint32_t rb = ((color & 0xFF00FF) * k + (d & 0xFF00FF) * inv) >> 8 & 0xFF00FF;
            const uint32_t g = ((color & 0x00FF00) * k + (d & 0x00FF00) * inv) >> 8 & 0x00FF00;
            out[xx] = 0xFF000000u | rb | g;
        }
    }
}

void Canvas::cover(int x, int y, const uint8_t* cover, int w, int h, Color color) {
    x = side(x, w);
    for (int yy = std::max(y, top_); yy < std::min(y + h, bottom_); ++yy)
        for (int xx = std::max(x, left_); xx < std::min(x + w, right_); ++xx)
            if (const uint8_t k = cover[static_cast<ptrdiff_t>(yy - y) * w + (xx - x)]) shade_row(row(yy) + xx, 1, color, k + (k >> 7));
}

void Canvas::indexed(int x, int y, int to_w, int to_h, const uint8_t* pixels, int w, int h, const uint32_t* colors) {
    if (to_w <= 0 || to_h <= 0 || w <= 0 || h <= 0) return;
    // Between four of the source, in 1/16; colours count as much as they cover.
    const auto place = [](int at, int to, int from, int& first, int& part) {
        const int64_t v = std::clamp<int64_t>(((2 * int64_t{at} + 1) * from * 8 / to) - 8, 0, int64_t{from - 1} * 16);
        first = static_cast<int>(v / 16);
        part = static_cast<int>(v % 16);
    };
    for (int dy = std::max(0, top_ - y); dy < to_h && y + dy < bottom_; ++dy) {
        uint32_t* out = row(y + dy);
        int sy, fy;
        place(dy, to_h, h, sy, fy);
        const uint8_t* line = pixels + static_cast<ptrdiff_t>(sy) * w;
        const uint8_t* next = fy ? line + w : line;
        for (int dx = std::max(0, left_ - x); dx < to_w && x + dx < right_; ++dx) {
            int sx, fx;
            place(dx, to_w, w, sx, fx);
            const int right = fx ? sx + 1 : sx;
            const uint32_t from[4] = {colors[line[sx]], colors[line[right]], colors[next[sx]], colors[next[right]]};
            const uint32_t weight[4] = {static_cast<uint32_t>((16 - fx) * (16 - fy)), static_cast<uint32_t>(fx * (16 - fy)),
                                        static_cast<uint32_t>((16 - fx) * fy), static_cast<uint32_t>(fx * fy)};
            uint32_t alpha = 0, r = 0, g = 0, b = 0;
            for (int i = 0; i < 4; ++i) {
                const uint32_t a = (from[i] >> 24) * weight[i];
                alpha += a;
                r += (from[i] >> 16 & 0xFF) * a, g += (from[i] >> 8 & 0xFF) * a, b += (from[i] & 0xFF) * a;
            }
            if (alpha == 0) continue;
            constexpr uint32_t kFull = 255 * 256;
            const uint32_t old = out[x + dx], left = kFull - alpha;
            const auto mix = [&](uint32_t sum, uint32_t was) { return (sum + was * left + kFull / 2) / kFull; };
            out[x + dx] = 0xFF000000u | mix(r, old >> 16 & 0xFF) << 16 | mix(g, old >> 8 & 0xFF) << 8 | mix(b, old & 0xFF);
        }
    }
}

void Canvas::image(int x, int y, const Image& image) {
    x = side(x, image.width);
    const int x0 = std::max(x, left_), x1 = std::min(x + image.width, right_);
    const int y0 = std::max(y, top_), y1 = std::min(y + image.height, bottom_);
    if (x0 >= x1) return;
    for (int yy = y0; yy < y1; ++yy) {
        const uint32_t* in = &image.pixels[static_cast<size_t>(yy - y) * image.width];
        std::copy(in + (x0 - x), in + (x1 - x), row(yy) + x0);
    }
}

namespace {
template <class Advance>
float width_of(const std::string& s, const Advance& advance) {
    float w = 0;
    for (const uint32_t c : visual_order(s))
        if (!is_over_letter(c)) w += advance(c);
    return w;
}
}  // namespace

int Canvas::measure(const Font& font, int size, const std::string& s) {
    if (!font.info_) return 0;
    return static_cast<int>(std::lround(width_of(s, [&](uint32_t c) { return font.glyph(c, size).advance; })));
}

int Canvas::text(const Font& font, int x, int y, int size, Color color,
                 const std::string& s, int max_x) {
    if (!font.info_) return x;
    std::string shown = s;
    if (x + measure(font, size, s) > max_x) {
        // Longest beginning that fits together with the dots.
        std::vector<size_t> ends{0};
        for (size_t i = 0; i < s.size(); ends.push_back(i)) next_codepoint(s, i);
        size_t low = 0, high = ends.size() - 1;
        while (low < high) {
            const size_t middle = (low + high + 1) / 2;
            if (x + measure(font, size, s.substr(0, ends[middle]) + "...") <= max_x) low = middle;
            else high = middle - 1;
        }
        shown = s.substr(0, ends[low]) + "...";
    }
    const int width = mirror_ < 0 ? 0 : measure(font, size, shown);
    float pen = static_cast<float>(side(x, width));
    // Of the last letter with the marks on it so far: its middle, and where the next mark goes.
    int middle = 0, above = y, below = y;
    const auto draw = [&](const Font::Glyph& g, int gx, int gy) {
        for (int yy = std::max(0, top_ - gy); yy < g.height && gy + yy < bottom_; ++yy) {
            uint32_t* out = row(gy + yy);
            const uint8_t* in = &g.coverage[static_cast<size_t>(yy) * g.width];
            for (int xx = std::max(0, left_ - gx); xx < g.width && gx + xx < right_; ++xx)
                if (in[xx]) out[gx + xx] = blend(out[gx + xx], color, in[xx]);
        }
    };
    const int gap = std::max(1, size / 24);
    const auto put_mark = [&](uint32_t mark) {
        const Font::Glyph& g = font.glyph(mark, size);
        const bool under = mark == 0x064D || mark == 0x0650 || mark == 0x0655;
        const int gy = under ? below + gap : above - gap - g.height;
        draw(g, middle - g.width / 2, gy);
        if (under) below = gy + g.height;
        else above = gy;
    };
    constexpr uint32_t kShadda = 0x0651;
    const auto order = visual_order(shown);
    for (size_t i = 0; i < order.size(); ++i) {
        const uint32_t cp = order[i];
        if (is_over_letter(cp)) {
            // Shadda is next to the letter, whatever was typed first.
            size_t end = i;
            while (end < order.size() && is_over_letter(order[end])) ++end;
            for (const bool first : {true, false})
                for (size_t k = i; k < end; ++k)
                    if ((order[k] == kShadda) == first) put_mark(order[k]);
            i = end - 1;
            continue;
        }
        const Font::Glyph& g = font.glyph(cp, size);
        const int gx = static_cast<int>(std::lround(pen)) + g.xoff, gy = y + g.yoff;
        draw(g, gx, gy);
        middle = gx + g.width / 2;
        above = gy;
        below = gy + g.height;
        pen += g.advance;
    }
    return mirror_ < 0 ? static_cast<int>(std::lround(pen)) : x + width;
}

std::vector<std::string> Canvas::wrap(const Font& font, int size, const std::string& text, int width,
                                      size_t max_lines) {
    std::vector<std::string> lines;
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find('\n', at), text.size());
        std::string line;
        for (size_t word = at; word < end;) {
            const size_t next = std::min(text.find(' ', word), end);
            const std::string longer = line.empty() ? text.substr(word, next - word)
                                                    : line + ' ' + text.substr(word, next - word);
            if (!line.empty() && measure(font, size, longer) > width) {
                if (lines.size() + 1 == max_lines) {
                    lines.push_back(line + "...");
                    return lines;
                }
                lines.push_back(line);
                line = text.substr(word, next - word);
            } else {
                line = longer;
            }
            word = next + 1;
        }
        lines.push_back(line);
        at = end + 1;
        if (lines.size() == max_lines) {
            if (at < text.size()) lines.back() += "...";
            break;
        }
    }
    return lines;
}

}  // namespace ui
