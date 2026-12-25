#include "player/yuv.h"

#include <emmintrin.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace player {
namespace {

// Coefficients in 1/8192. Inputs are scaled by 64, so (v * k) >> 16 leaves
// three fraction bits.
struct Matrix {
    int16_t y, rv, gu, gv, bu;
};
constexpr Matrix kBt601{9539, 13075, 3209, 6660, 16525};
constexpr Matrix kBt709{9539, 14686, 1747, 4366, 17305};

int mulhi(int a, int b) { return (a * b) >> 16; }
uint32_t clamp8(int v) { return static_cast<uint32_t>(std::min(255, std::max(0, v))); }

}  // namespace

Rect fit(int src_w, int src_h, int dst_w, int dst_h) {
    if (src_w <= 0 || src_h <= 0) return {0, 0, 0, 0};
    int w = dst_w;
    int h = static_cast<int>(static_cast<int64_t>(dst_w) * src_h / src_w);
    if (h > dst_h) {
        h = dst_h;
        w = static_cast<int>(static_cast<int64_t>(dst_h) * src_w / src_h);
    }
    return {(dst_w - w) / 2, (dst_h - h) / 2, w, h};
}

namespace {

// Samples of both kinds are brought to 1/64 of an 8-bit step around their zero.
int scaled(uint8_t v, int zero) { return (v - zero) * 64; }
int scaled(uint16_t v, int zero) { return (v - zero * 4) * 16; }

__m128i load_scaled(const uint8_t* from, int zero) {
    const __m128i v = _mm_unpacklo_epi8(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(from)),
                                        _mm_setzero_si128());
    return _mm_slli_epi16(_mm_sub_epi16(v, _mm_set1_epi16(static_cast<int16_t>(zero))), 6);
}
__m128i load_scaled(const uint16_t* from, int zero) {
    const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(from));
    return _mm_slli_epi16(_mm_sub_epi16(v, _mm_set1_epi16(static_cast<int16_t>(zero * 4))), 4);
}

template <typename Sample>
void row_scalar(const Sample* y, const Sample* uv, uint32_t* out, int width, bool hd) {
    const Matrix& m = hd ? kBt709 : kBt601;
    for (int x = 0; x < width; ++x) {
        const int yy = mulhi(scaled(y[x], 16), m.y);
        const int u = scaled(uv[x & ~1], 128), v = scaled(uv[x | 1], 128);
        const uint32_t r = clamp8((yy + mulhi(v, m.rv) + 4) >> 3);
        const uint32_t g = clamp8((yy - mulhi(u, m.gu) - mulhi(v, m.gv) + 4) >> 3);
        const uint32_t b = clamp8((yy + mulhi(u, m.bu) + 4) >> 3);
        out[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
    }
}

template <typename Sample>
void row_simd(const Sample* y, const Sample* uv, uint32_t* out, int width, bool hd) {
    const Matrix& m = hd ? kBt709 : kBt601;
    const __m128i ones = _mm_set1_epi8(-1);
    const __m128i ky = _mm_set1_epi16(m.y), krv = _mm_set1_epi16(m.rv), kgu = _mm_set1_epi16(m.gu),
                  kgv = _mm_set1_epi16(m.gv), kbu = _mm_set1_epi16(m.bu), round = _mm_set1_epi16(4);
    int x = 0;
    for (; x + 8 <= width; x += 8) {
        const __m128i luma = _mm_add_epi16(_mm_mulhi_epi16(load_scaled(y + x, 16), ky), round);
        const __m128i chroma = load_scaled(uv + x, 128);
        const __m128i u = _mm_shufflehi_epi16(
            _mm_shufflelo_epi16(chroma, _MM_SHUFFLE(2, 2, 0, 0)), _MM_SHUFFLE(2, 2, 0, 0));
        const __m128i v = _mm_shufflehi_epi16(
            _mm_shufflelo_epi16(chroma, _MM_SHUFFLE(3, 3, 1, 1)), _MM_SHUFFLE(3, 3, 1, 1));

        const __m128i r = _mm_srai_epi16(_mm_add_epi16(luma, _mm_mulhi_epi16(v, krv)), 3);
        const __m128i g = _mm_srai_epi16(
            _mm_sub_epi16(_mm_sub_epi16(luma, _mm_mulhi_epi16(u, kgu)), _mm_mulhi_epi16(v, kgv)), 3);
        const __m128i b = _mm_srai_epi16(_mm_add_epi16(luma, _mm_mulhi_epi16(u, kbu)), 3);

        const __m128i bg = _mm_unpacklo_epi8(_mm_packus_epi16(b, b), _mm_packus_epi16(g, g));
        const __m128i ra = _mm_unpacklo_epi8(_mm_packus_epi16(r, r), ones);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + x), _mm_unpacklo_epi16(bg, ra));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + x + 4), _mm_unpackhi_epi16(bg, ra));
    }
    row_scalar(y + x, uv + x, out + x, width - x, hd);
}

template <typename Sample>
void draw(const Nv12Image& im, uint32_t* dst, int dst_stride, Rect rect, int from, int to) {
    const bool hd = im.height >= 720;
    const bool scale_x = rect.w != im.width;

    std::vector<int> map;
    std::vector<Sample> line_y, line_uv;
    if (scale_x) {
        map.resize(rect.w);
        line_y.resize(rect.w + 1);
        line_uv.resize(rect.w + 2);
        for (int x = 0; x < rect.w; ++x)
            map[x] = static_cast<int>(static_cast<int64_t>(x) * im.width / rect.w);
    }
    int previous = -1;
    for (int row = from; row < to; ++row) {
        const int sy = static_cast<int>(static_cast<int64_t>(row) * im.height / rect.h);
        uint32_t* out = dst + static_cast<ptrdiff_t>(rect.y + row) * dst_stride + rect.x;
        if (sy == previous) {
            std::memcpy(out, out - dst_stride, static_cast<size_t>(rect.w) * 4);
            continue;
        }
        previous = sy;
        const auto* y = reinterpret_cast<const Sample*>(im.y + static_cast<ptrdiff_t>(sy) * im.pitch);
        const auto* uv = reinterpret_cast<const Sample*>(im.uv + static_cast<ptrdiff_t>(sy / 2) * im.pitch);
        if (scale_x) {
            for (int x = 0; x < rect.w; ++x) line_y[x] = y[map[x]];
            for (int x = 0; x < rect.w; x += 2) {
                line_uv[x] = uv[map[x] & ~1];
                line_uv[x + 1] = uv[map[x] | 1];
            }
            y = line_y.data();
            uv = line_uv.data();
        }
        row_simd(y, uv, out, rect.w, hd);
    }
}

}  // namespace

void nv12_row_scalar(const uint8_t* y, const uint8_t* uv, uint32_t* out, int width, bool hd) {
    row_scalar(y, uv, out, width, hd);
}
void nv12_row_scalar(const uint16_t* y, const uint16_t* uv, uint32_t* out, int width, bool hd) {
    row_scalar(y, uv, out, width, hd);
}
void nv12_row(const uint8_t* y, const uint8_t* uv, uint32_t* out, int width, bool hd) {
    row_simd(y, uv, out, width, hd);
}
void nv12_row(const uint16_t* y, const uint16_t* uv, uint32_t* out, int width, bool hd) {
    row_simd(y, uv, out, width, hd);
}

void draw_nv12(const Nv12Image& image, uint32_t* dst, int dst_stride, Rect rect, int from, int to) {
    from = std::max(from, 0);
    to = std::min(to, rect.h);
    if (image.width <= 0 || image.height <= 0 || rect.w <= 0 || from >= to) return;
    if (image.deep) draw<uint16_t>(image, dst, dst_stride, rect, from, to);
    else draw<uint8_t>(image, dst, dst_stride, rect, from, to);
}
void draw_nv12(const Nv12Image& image, uint32_t* dst, int dst_stride, Rect rect) {
    draw_nv12(image, dst, dst_stride, rect, 0, rect.h);
}

}  // namespace player
