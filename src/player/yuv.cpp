#include "player/yuv.h"

#include <emmintrin.h>

#include <algorithm>
#include <cmath>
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
constexpr Matrix kBt2020{9539, 13752, 1535, 5328, 17546};

// SMPTE ST 2084, light in units of 10000 nits.
double pq_signal(double light) {
    const double p = std::pow(light, 0.1593017578125);
    return std::pow((0.8359375 + 18.8515625 * p) / (1 + 18.6875 * p), 78.84375);
}
double pq_light(double signal) {
    const double p = std::pow(signal, 1 / 78.84375);
    return std::pow(std::max(0.0, p - 0.8359375) / (18.8515625 - 18.6875 * p), 1 / 0.1593017578125);
}
// ARIB STD-B67 on a screen of 1000 nits, as if every colour were grey.
double hlg_light(double signal) {
    const double scene = signal <= 0.5 ? signal * signal / 3 : (std::exp((signal - 0.55991073) / 0.17883277) + 0.28466892) / 12;
    return 0.1 * std::pow(scene, 1.2);
}
// The curve of BT.2390 from 1000 nits to 203, the white of ordinary pictures in HDR.
// What is dark stays as it is.
double tone_mapped(double light) {
    const double source = pq_signal(0.1), white = pq_signal(0.0203) / source, knee = 1.5 * white - 0.5;
    double e = std::min(1.0, pq_signal(light) / source);
    if (e > knee) {
        const double t = (e - knee) / (1 - knee), t2 = t * t, t3 = t2 * t;
        e = (2 * t3 - 3 * t2 + 1) * knee + (t3 - 2 * t2 + t) * (1 - knee) + (3 * t2 - 2 * t3) * white;
    }
    return std::min(1.0, pq_light(e * source) / 0.0203);
}

int mulhi(int a, int b) { return (a * b) >> 16; }
uint32_t clamp8(int v) { return static_cast<uint32_t>(std::min(255, std::max(0, v))); }

}  // namespace

HdrTables::HdrTables(bool hlg) {
    for (int i = 0; i < 2048; ++i) {
        const double s = std::min(1.0, i / 2040.0);
        light[i] = static_cast<int16_t>(std::lround(16383 * tone_mapped(hlg ? hlg_light(s) : pq_light(s))));
    }
    for (int i = 0; i < 16384; ++i) {
        const double l = i / 16383.0;
        signal[i] = static_cast<uint8_t>(std::lround(255 * (l <= 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1 / 2.4) - 0.055)));
    }
}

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

// Eight pixels.
void hdr_block(const uint16_t* y, const uint16_t* uv, uint32_t* out, const HdrTables& t) {
    const Matrix& m = kBt2020;
    const auto k = [](int v) { return _mm_set1_epi16(static_cast<int16_t>(v)); };
    const __m128i luma = _mm_mulhi_epi16(load_scaled(y, 16), k(m.y)), chroma = load_scaled(uv, 128);
    const __m128i u = _mm_shufflehi_epi16(_mm_shufflelo_epi16(chroma, _MM_SHUFFLE(2, 2, 0, 0)), _MM_SHUFFLE(2, 2, 0, 0));
    const __m128i v = _mm_shufflehi_epi16(_mm_shufflelo_epi16(chroma, _MM_SHUFFLE(3, 3, 1, 1)), _MM_SHUFFLE(3, 3, 1, 1));
    const __m128i zero = _mm_setzero_si128();
    alignas(16) uint16_t r[8], g[8], b[8];
    const auto keep = [&](uint16_t* to, __m128i value, int most) {
        _mm_store_si128(reinterpret_cast<__m128i*>(to), _mm_min_epi16(_mm_max_epi16(value, zero), k(most)));
    };
    keep(r, _mm_add_epi16(luma, _mm_mulhi_epi16(v, k(m.rv))), 2047);
    keep(g, _mm_sub_epi16(_mm_sub_epi16(luma, _mm_mulhi_epi16(u, k(m.gu))), _mm_mulhi_epi16(v, k(m.gv))), 2047);
    keep(b, _mm_add_epi16(luma, _mm_mulhi_epi16(u, k(m.bu))), 2047);

    alignas(16) int16_t rg[16], bb[16];
    for (int i = 0; i < 8; ++i) {
        rg[2 * i] = t.light[r[i]];
        rg[2 * i + 1] = t.light[g[i]];
        bb[2 * i] = t.light[b[i]];
        bb[2 * i + 1] = 2048;  // rounds
    }
    // BT.2020 to BT.709, in 1/4096. Every row adds up to one: white stays white.
    const auto mix = [&](uint16_t* to, int kr, int kg, int kb) {
        const __m128i first = _mm_unpacklo_epi16(k(kr), k(kg)), second = _mm_unpacklo_epi16(k(kb), k(1));
        const auto half = [&](int at) {
            const __m128i a = _mm_madd_epi16(_mm_load_si128(reinterpret_cast<const __m128i*>(rg + at)), first);
            const __m128i c = _mm_madd_epi16(_mm_load_si128(reinterpret_cast<const __m128i*>(bb + at)), second);
            return _mm_srai_epi32(_mm_add_epi32(a, c), 12);
        };
        keep(to, _mm_packs_epi32(half(0), half(8)), 16383);
    };
    mix(r, 6801, -2407, -298);
    mix(g, -510, 4640, -34);
    mix(b, -74, -412, 4582);
    for (int i = 0; i < 8; ++i)
        out[i] = 0xFF000000u | static_cast<uint32_t>(t.signal[r[i]]) << 16 | static_cast<uint32_t>(t.signal[g[i]]) << 8 | t.signal[b[i]];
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
        if constexpr (sizeof(Sample) == 2) {
            if (im.hdr) {
                hdr_row(y, uv, out, rect.w, *im.hdr);
                continue;
            }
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

void hdr_row(const uint16_t* y, const uint16_t* uv, uint32_t* out, int width, const HdrTables& tables) {
    int x = 0;
    for (; x + 8 <= width; x += 8) hdr_block(y + x, uv + x, out + x, tables);
    if (x == width) return;
    uint16_t last_y[8] = {}, last_uv[8] = {};
    uint32_t last[8];
    const size_t rest = static_cast<size_t>(width - x);
    std::memcpy(last_y, y + x, rest * 2);
    std::memcpy(last_uv, uv + x, (rest + 1) / 2 * 4);
    hdr_block(last_y, last_uv, last, tables);
    std::memcpy(out + x, last, rest * 4);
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
