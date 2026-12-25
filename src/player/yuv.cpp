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

void nv12_row_scalar(const uint8_t* y, const uint8_t* uv, uint32_t* out, int width, bool hd) {
    const Matrix& m = hd ? kBt709 : kBt601;
    for (int x = 0; x < width; ++x) {
        const int yy = mulhi((y[x] - 16) * 64, m.y);
        const int u = (uv[x & ~1] - 128) * 64;
        const int v = (uv[x | 1] - 128) * 64;
        const uint32_t r = clamp8((yy + mulhi(v, m.rv) + 4) >> 3);
        const uint32_t g = clamp8((yy - mulhi(u, m.gu) - mulhi(v, m.gv) + 4) >> 3);
        const uint32_t b = clamp8((yy + mulhi(u, m.bu) + 4) >> 3);
        out[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
    }
}

void nv12_row(const uint8_t* y, const uint8_t* uv, uint32_t* out, int width, bool hd) {
    const Matrix& m = hd ? kBt709 : kBt601;
    const __m128i zero = _mm_setzero_si128(), ones = _mm_set1_epi8(-1);
    const __m128i ky = _mm_set1_epi16(m.y), krv = _mm_set1_epi16(m.rv),
                  kgu = _mm_set1_epi16(m.gu), kgv = _mm_set1_epi16(m.gv),
                  kbu = _mm_set1_epi16(m.bu), round = _mm_set1_epi16(4);
    int x = 0;
    for (; x + 8 <= width; x += 8) {
        __m128i luma = _mm_unpacklo_epi8(
            _mm_loadl_epi64(reinterpret_cast<const __m128i*>(y + x)), zero);
        luma = _mm_slli_epi16(_mm_sub_epi16(luma, _mm_set1_epi16(16)), 6);
        luma = _mm_add_epi16(_mm_mulhi_epi16(luma, ky), round);

        __m128i chroma = _mm_unpacklo_epi8(
            _mm_loadl_epi64(reinterpret_cast<const __m128i*>(uv + x)), zero);
        chroma = _mm_slli_epi16(_mm_sub_epi16(chroma, _mm_set1_epi16(128)), 6);
        const __m128i u = _mm_shufflehi_epi16(
            _mm_shufflelo_epi16(chroma, _MM_SHUFFLE(2, 2, 0, 0)), _MM_SHUFFLE(2, 2, 0, 0));
        const __m128i v = _mm_shufflehi_epi16(
            _mm_shufflelo_epi16(chroma, _MM_SHUFFLE(3, 3, 1, 1)), _MM_SHUFFLE(3, 3, 1, 1));

        const __m128i r = _mm_srai_epi16(_mm_add_epi16(luma, _mm_mulhi_epi16(v, krv)), 3);
        const __m128i g = _mm_srai_epi16(
            _mm_sub_epi16(_mm_sub_epi16(luma, _mm_mulhi_epi16(u, kgu)),
                          _mm_mulhi_epi16(v, kgv)), 3);
        const __m128i b = _mm_srai_epi16(_mm_add_epi16(luma, _mm_mulhi_epi16(u, kbu)), 3);

        const __m128i bg = _mm_unpacklo_epi8(_mm_packus_epi16(b, b), _mm_packus_epi16(g, g));
        const __m128i ra = _mm_unpacklo_epi8(_mm_packus_epi16(r, r), ones);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + x), _mm_unpacklo_epi16(bg, ra));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out + x + 4), _mm_unpackhi_epi16(bg, ra));
    }
    nv12_row_scalar(y + x, uv + x, out + x, width - x, hd);
}

void draw_nv12(const Nv12Image& im, uint32_t* dst, int dst_stride, Rect rect) {
    if (im.width <= 0 || im.height <= 0 || rect.w <= 0 || rect.h <= 0) return;
    const bool hd = im.height >= 720;
    const bool scale_x = rect.w != im.width;

    std::vector<int> map;
    std::vector<uint8_t> line_y, line_uv;
    if (scale_x) {
        map.resize(rect.w);
        line_y.resize(rect.w + 1);
        line_uv.resize(rect.w + 2);
        for (int x = 0; x < rect.w; ++x)
            map[x] = static_cast<int>(static_cast<int64_t>(x) * im.width / rect.w);
    }
    int previous = -1;
    for (int row = 0; row < rect.h; ++row) {
        const int sy = static_cast<int>(static_cast<int64_t>(row) * im.height / rect.h);
        uint32_t* out = dst + static_cast<ptrdiff_t>(rect.y + row) * dst_stride + rect.x;
        if (sy == previous) {
            std::memcpy(out, out - dst_stride, static_cast<size_t>(rect.w) * 4);
            continue;
        }
        previous = sy;
        const uint8_t* y = im.y + static_cast<ptrdiff_t>(sy) * im.pitch;
        const uint8_t* uv = im.uv + static_cast<ptrdiff_t>(sy / 2) * im.pitch;
        if (scale_x) {
            for (int x = 0; x < rect.w; ++x) line_y[x] = y[map[x]];
            for (int x = 0; x < rect.w; x += 2) {
                line_uv[x] = uv[map[x] & ~1];
                line_uv[x + 1] = uv[map[x] | 1];
            }
            y = line_y.data();
            uv = line_uv.data();
        }
        nv12_row(y, uv, out, rect.w, hd);
    }
}

}  // namespace player
