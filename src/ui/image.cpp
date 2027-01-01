#include "ui/image.h"

#include <algorithm>
#include <cmath>
#include <memory>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_THREAD_LOCALS
#define STBI_MAX_DIMENSIONS 8192
#include "stb/stb_image.h"
#pragma GCC diagnostic pop
#include "webp/src/webp/decode.h"

namespace ui {
namespace {

// How much each source pixel adds to one target pixel, in 1/65536.
struct Weights {
    int first = 0;
    std::vector<uint32_t> share;
};

// Averages when shrinking, interpolates when enlarging.
std::vector<Weights> weights(double from, double size, int source, int target) {
    std::vector<Weights> all(static_cast<size_t>(target));
    const double step = size / target, reach = std::max(1.0, step);
    for (int i = 0; i < target; ++i) {
        const double centre = from + (i + 0.5) * step - 0.5;
        const int first = std::max(0, static_cast<int>(std::ceil(centre - reach)));
        const int last = std::min(source - 1, static_cast<int>(std::floor(centre + reach)));
        std::vector<double> w;
        double sum = 0;
        for (int s = first; s <= last; ++s) {
            w.push_back(std::max(1e-6, 1 - std::fabs(s - centre) / reach));
            sum += w.back();
        }
        Weights& out = all[static_cast<size_t>(i)];
        out.first = std::min(first, source - 1);
        for (const double v : w) out.share.push_back(static_cast<uint32_t>(v / sum * 65536));
        if (out.share.empty()) out.share.push_back(65536);
    }
    return all;
}

// `channels` bytes a pixel, red first. Large WebP pictures are refused like stb_image does.
std::unique_ptr<uint8_t, void (*)(void*)> decode(const std::string& file, int& w, int& h, int channels) {
    const auto* data = reinterpret_cast<const uint8_t*>(file.data());
    if (file.compare(0, 4, "RIFF") == 0) {
        if (!WebPGetInfo(data, file.size(), &w, &h) || w > STBI_MAX_DIMENSIONS || h > STBI_MAX_DIMENSIONS)
            return {nullptr, WebPFree};
        return {(channels == 4 ? WebPDecodeRGBA : WebPDecodeRGB)(data, file.size(), &w, &h), WebPFree};
    }
    int found = 0;
    return {stbi_load_from_memory(data, static_cast<int>(file.size()), &w, &h, &found, channels), stbi_image_free};
}

// The part of `pixels` (`w` wide, N bytes each) that `across` and `down` describe.
template <int N>
void resize(const uint8_t* pixels, int w, const std::vector<Weights>& across, const std::vector<Weights>& down, Image& out) {
    const int width = static_cast<int>(across.size()), height = static_cast<int>(down.size());
    // Rows first. Only those rows that are used.
    const int top = down.front().first;
    const int rows = down.back().first + static_cast<int>(down.back().share.size()) - top;
    std::vector<uint8_t> narrow(static_cast<size_t>(rows) * width * N);
    for (int y = 0; y < rows; ++y) {
        const uint8_t* in = pixels + static_cast<size_t>(top + y) * w * N;
        uint8_t* to = &narrow[static_cast<size_t>(y) * width * N];
        for (int x = 0; x < width; ++x, to += N) {
            const Weights& a = across[static_cast<size_t>(x)];
            uint32_t sum[N] = {};
            const uint8_t* p = in + static_cast<size_t>(a.first) * N;
            for (const uint32_t share : a.share)
                for (uint32_t& s : sum) s += share * *p++;
            for (int c = 0; c < N; ++c) to[c] = static_cast<uint8_t>(std::min(255u, (sum[c] + 32768) >> 16));
        }
    }
    out.width = width;
    out.height = height;
    out.pixels.resize(static_cast<size_t>(width) * height);
    std::vector<uint32_t> sum(static_cast<size_t>(width) * N);
    for (int y = 0; y < height; ++y) {
        const Weights& a = down[static_cast<size_t>(y)];
        std::fill(sum.begin(), sum.end(), 32768);
        const uint8_t* p = &narrow[static_cast<size_t>(a.first - top) * width * N];
        for (const uint32_t share : a.share)
            for (uint32_t& s : sum) s += share * *p++;
        uint32_t* to = &out.pixels[static_cast<size_t>(y) * width];
        for (size_t x = 0; x < static_cast<size_t>(width); ++x) {
            const auto c = [&](size_t n) { return std::min(255u, sum[x * N + n] >> 16); };
            to[x] = (N == 4 ? c(N - 1) << 24 : 0xFF000000u) | c(0) << 16 | c(1) << 8 | c(2);
        }
    }
}

}  // namespace

bool decode_image(const std::string& file, int width, int height, Image& out) {
    int w = 0, h = 0;
    if (file.size() > 64u << 20 || width <= 0 || height <= 0) return false;
    const auto pixels = decode(file, w, h, 3);
    if (!pixels || w <= 0 || h <= 0) return false;

    // The part of the picture with the shape of the target.
    double cw = w, ch = h;
    if (cw * height > ch * width) cw = ch * width / height;
    else ch = cw * height / width;
    const auto across = weights((w - cw) / 2, cw, w, width);
    const auto down = weights((h - ch) / 2, ch, h, height);
    resize<3>(pixels.get(), w, across, down, out);
    return true;
}

bool decode_logo(const std::string& file, int width, int height, Image& out) {
    int w = 0, h = 0;
    if (file.size() > 64u << 20 || width <= 0 || height <= 0) return false;
    const auto pixels = decode(file, w, h, 4);
    if (!pixels || w <= 0 || h <= 0) return false;
    out = {};
    out.clear = true;
    int left = w, right = 0, top = h, bottom = 0;
    uint64_t light = 0, covered = 0;
    for (int y = 0; y < h; ++y) {
        uint8_t* p = pixels.get() + static_cast<size_t>(y) * w * 4;
        for (int x = 0; x < w; ++x, p += 4) {
            const uint32_t a = p[3];
            for (int c = 0; c < 3; ++c) p[c] = static_cast<uint8_t>((p[c] * a + 127) / 255);
            if (a < 16) continue;
            left = std::min(left, x), right = std::max(right, x + 1);
            top = std::min(top, y), bottom = y + 1;
            light += (p[0] * 3u + p[1] * 6u + p[2]) / 10;
            covered += a;
        }
    }
    constexpr uint64_t kDark = 70;  // of 255
    // A picture without a hole is no logo: it would be a box on the page.
    if (covered == 0 || light * 255 < covered * kDark || covered >= uint64_t{255} * w * h * 97 / 100) return true;
    const double scale = std::min(static_cast<double>(width) / (right - left), static_cast<double>(height) / (bottom - top));
    const int to_w = std::clamp(static_cast<int>(std::lround((right - left) * scale)), 1, width), to_h = std::clamp(static_cast<int>(std::lround((bottom - top) * scale)), 1, height);
    resize<4>(pixels.get(), w, weights(left, right - left, w, to_w), weights(top, bottom - top, h, to_h), out);
    return true;
}

}  // namespace ui
