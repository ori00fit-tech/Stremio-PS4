// Host tests for the platform-independent code. With an argument, also writes
// PPM previews of the screens into that directory.
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>

#include "app/films.h"
#include "app/m0_screen.h"
#include "app/log_text.h"
#include "app/chapters.h"
#include "app/sound_menu.h"
#include "app/source_menu.h"
#include "player/stretch.h"
#include "player/vobsub.h"
#include "app/player_view.h"
#include "app/shell.h"
#include "nlohmann/json.hpp"
#include "app/source_watch.h"
#include "app/translation.h"
#include "player/timing.h"
#include "stremio/release.h"
#include "stremio/request_queue.h"
#include "app/start_guard.h"
#include "network/block_cache.h"
#include "network/disk_cache.h"
#include "network/http_error.h"
#include "ui/theme.h"
#include "app/settings.h"
#include "app/taste.h"
#include "app/subtitle_menu.h"
#include "network/patience.h"
#include "network/web.h"
#include "platform/crew.h"
#include "platform/files.h"
#include "server/capacity.h"
#include "server/local_server.h"
#include "server/piece_buffer.h"
#include "server/pretend_swarm.h"
#include "server/socket.h"
#include "torrent/link.h"
#include "torrent/metadata.h"
#include "torrent/pretend_seeder.h"
#include "torrent/torrent.h"
#include "player/decoder_config.h"
#include "player/frame_order.h"
#include "player/hevc_sps.h"
#include "player/inflate.h"
#include "player/run_check.h"
#include "player/subtitles.h"
#include "player/yuv.h"
#include "stremio/addons/manifest.h"
#include "ui/arabic.h"
#include "ui/canvas.h"
#include "ui/image.h"
#include "ui/image_loader.h"
#include "network/troubled.h"
#include "ui/utf8.h"
#include "ui/words.h"

#define CHECK(condition)                                                        \
    do {                                                                        \
        if (!(condition)) {                                                     \
            std::fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #condition); \
            std::exit(1);                                                       \
        }                                                                       \
    } while (0)

namespace {

std::vector<uint8_t> read(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), {}};
}

void test_manifest() {
    const auto file = read(std::string(SOURCE_DIR) + "/assets/m0/manifest.json");
    stremio::Manifest m;
    std::string error;
    CHECK(stremio::parse_manifest({file.begin(), file.end()}, m, error));
    CHECK(m.id == "org.stremio-ps4.selftest" && m.version == "1.0.0");
    CHECK((m.resources == std::vector<std::string>{"catalog", "stream"}));
    CHECK(m.types.size() == 2 && m.catalogs.size() == 1 && m.catalogs[0].id == "top");

    for (const char* bad : {"", "{", "[]", "null", "{\"id\":1}", "<html></html>",
                            R"({"id":"a","name":"b","version":"1"})"}) {
        error.clear();
        CHECK(!stremio::parse_manifest(bad, m, error) && !error.empty());
    }
    // Wrong types inside otherwise valid manifests must not throw.
    CHECK(stremio::parse_manifest(
        R"({"id":"a","name":"b","version":"1","resources":[1,null,{}],"types":[2],"catalogs":[3,{"id":4}]})",
        m, error));
    CHECK(m.resources.empty() && m.types.empty() && m.catalogs.size() == 1);
}

void test_yuv() {
    // The SIMD path must match the scalar one, and that one the BT.709/601 maths.
    std::mt19937 rng(2);
    for (int round = 0; round < 200; ++round) {
        uint8_t y[64], uv[64];
        uint32_t a[64], b[64];
        for (int i = 0; i < 64; ++i) y[i] = rng(), uv[i] = rng();
        const int width = 1 + static_cast<int>(rng() % 64);
        const bool hd = round & 1;
        player::nv12_row(y, uv, a, width, hd);
        player::nv12_row_scalar(y, uv, b, width, hd);
        CHECK(std::memcmp(a, b, static_cast<size_t>(width) * 4) == 0);

        const double kr = hd ? 0.2126 : 0.299, kb = hd ? 0.0722 : 0.114, kg = 1 - kr - kb;
        for (int x = 0; x < width; ++x) {
            const double luma = (y[x] - 16) / 219.0;
            const double cb = (uv[x & ~1] - 128) / 224.0, cr = (uv[x | 1] - 128) / 224.0;
            const double rgb[3] = {luma + 2 * (1 - kr) * cr,
                                   luma - 2 * (1 - kr) * kr / kg * cr - 2 * (1 - kb) * kb / kg * cb,
                                   luma + 2 * (1 - kb) * cb};
            for (int c = 0; c < 3; ++c) {
                const double want = std::fmin(255, std::fmax(0, rgb[c] * 255));
                CHECK(std::fabs(want - ((a[x] >> (16 - 8 * c)) & 0xFF)) <= 1.0);
            }
        }
    }
    const player::Rect wide = player::fit(1920, 800, 1920, 1080);
    CHECK(wide.x == 0 && wide.w == 1920 && wide.h == 800 && wide.y == 140);
    const player::Rect tall = player::fit(640, 480, 1920, 1080);
    CHECK(tall.w == 1440 && tall.h == 1080 && tall.x == 240);
    CHECK(player::fit(0, 10, 5, 5).w == 0);
}

// Scaling must read only inside the source and write only inside the rectangle
// (the source buffers are exact size, so the sanitizer catches overruns).
void test_scaling() {
    for (const auto& [sw, sh] : {std::pair{1920, 1080}, {1280, 720}, {854, 480}, {17, 9}, {1, 1}}) {
        const int pitch = (sw + 1) / 2 * 2;
        std::vector<uint8_t> y(static_cast<size_t>(pitch) * sh, 235);
        std::vector<uint8_t> uv(static_cast<size_t>(pitch) * ((sh + 1) / 2), 128);
        std::vector<uint32_t> out(400 * 300, 1);
        const player::Rect r{11, 7, 333, 222};
        player::draw_nv12({y.data(), uv.data(), pitch, sw, sh}, out.data(), 400, r);
        for (int j = 0; j < 300; ++j)
            for (int i = 0; i < 400; ++i) {
                const bool in = i >= r.x && i < r.x + r.w && j >= r.y && j < r.y + r.h;
                CHECK(out[static_cast<size_t>(j) * 400 + i] == (in ? 0xFFFFFFFFu : 1u));
            }
    }
}

// 10-bit samples: against the exact formula, and equal to 8 bits for the same colours.
void test_deep_colours() {
    std::mt19937 rng(5);
    for (int round = 0; round < 200; ++round) {
        uint16_t y[64], uv[64];
        uint8_t y8[64], uv8[64];
        uint32_t a[64], b[64], c[64];
        const bool same = round % 4 == 0, hd = round & 1;
        for (int i = 0; i < 64; ++i) {
            y8[i] = rng(), uv8[i] = rng();
            y[i] = same ? y8[i] * 4 : rng() % 1024;
            uv[i] = same ? uv8[i] * 4 : rng() % 1024;
        }
        const int width = 1 + static_cast<int>(rng() % 64);
        player::nv12_row(y, uv, a, width, hd);
        player::nv12_row_scalar(y, uv, b, width, hd);
        CHECK(std::memcmp(a, b, static_cast<size_t>(width) * 4) == 0);
        if (same) {
            player::nv12_row(y8, uv8, c, width, hd);
            CHECK(std::memcmp(a, c, static_cast<size_t>(width) * 4) == 0);
        }
        const double kr = hd ? 0.2126 : 0.299;
        for (int x = 0; x < width; ++x) {
            const double red = (y[x] - 64) / 876.0 + 2 * (1 - kr) * (uv[x | 1] - 512) / 896.0;
            const double want = std::fmin(255, std::fmax(0, red * 255));
            CHECK(std::fabs(want - ((a[x] >> 16) & 0xFF)) <= 1.0);
        }
    }
}

// Against the formulas themselves: BT.2100, BT.2390, BT.2087.
void test_hdr_colours() {
    const auto pq = [](double l) { const double p = std::pow(l, 2610.0 / 16384); return std::pow((3424.0 / 4096 + 2413.0 / 128 * p) / (1 + 2392.0 / 128 * p), 2523.0 / 32); };
    const auto light = [](double e) { const double p = std::pow(e, 32 / 2523.0); return std::pow(std::fmax(p - 3424.0 / 4096, 0) / (2413.0 / 128 - 2392.0 / 128 * p), 16384 / 2610.0); };
    const auto shown = [&](double e, bool hlg) {  // light of 0..1 on the screen
        e = std::fmin(1, std::fmax(0, e));
        if (hlg) e = pq(0.1 * std::pow(e <= 0.5 ? e * e / 3 : (std::exp((e - 0.55991073) / 0.17883277) + 0.28466892) / 12, 1.2));
        const double top = pq(0.1), white = pq(0.0203) / top, ks = 1.5 * white - 0.5;
        e = std::fmin(1, e / top);
        if (e > ks) {
            const double t = (e - ks) / (1 - ks);
            e = (2 * t * t * t - 3 * t * t + 1) * ks + (t * t * t - 2 * t * t + t) * (1 - ks) + (3 * t * t - 2 * t * t * t) * white;
        }
        return light(e * top) / 0.0203;
    };
    const auto signal = [](double l) { l = std::fmin(1, std::fmax(0, l)); return 255 * (l <= 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1 / 2.4) - 0.055); };
    std::mt19937 rng(8);
    for (const bool hlg : {false, true}) {
        const auto tables = std::make_unique<player::HdrTables>(hlg);
        double worst = 0, sum = 0;
        int count = 0;
        for (int round = 0; round < 400; ++round) {
            uint16_t y[32], uv[32];
            uint32_t out[33];
            const int width = 1 + static_cast<int>(rng() % 32), spread = round % 2 ? 60 : 300;
            for (int i = 0; i < 32; ++i) y[i] = 64 + rng() % 877, uv[i] = 512 - spread + rng() % (2 * spread);
            out[width] = 7;
            player::hdr_row(y, uv, out, width, *tables);
            CHECK(out[width] == 7);
            for (int x = 0; x < width; ++x) {
                const double l = (y[x] - 64) / 876.0, cb = (uv[x & ~1] - 512) / 896.0, cr = (uv[x | 1] - 512) / 896.0;
                const double r = shown(l + 1.4746 * cr, hlg), g = shown(l - 0.16455 * cb - 0.57135 * cr, hlg), b = shown(l + 1.8814 * cb, hlg);
                const double want[3] = {signal(1.660491 * r - 0.587641 * g - 0.07285 * b), signal(-0.12455 * r + 1.1329 * g - 0.008349 * b),
                                        signal(-0.018151 * r - 0.100579 * g + 1.11873 * b)};
                for (int i = 0; i < 3; ++i) {
                    const double off = std::fabs(want[i] - ((out[x] >> (16 - 8 * i)) & 0xFF));
                    worst = std::fmax(worst, off);
                    sum += off;
                    ++count;
                }
            }
        }
        std::printf("hdr %s: %.2f of 255 from the formula, at most %.1f\n", hlg ? "hlg" : "pq", sum / count, worst);
        // Most where a colour nearly leaves BT.709: there one step of the source is as much.
        CHECK(sum / count < 0.5 && worst < 13);
        // Greys stay grey and never get darker; black and the brightest are the screen's.
        uint32_t before = 0;
        for (int v = 64; v <= 940; ++v) {
            const uint16_t y[2] = {static_cast<uint16_t>(v), static_cast<uint16_t>(v)}, uv[2] = {512, 512};
            uint32_t out[2];
            player::hdr_row(y, uv, out, 2, *tables);
            const uint32_t red = (out[0] >> 16) & 0xFF;
            CHECK(out[0] == (0xFF000000u | red * 0x010101u) && red >= before && (v > 64 || red == 0));
            before = red;
        }
        CHECK(before == 255);
    }
}

void test_hevc_transfer() {
    // 320x180, 10 bits, PQ, written by x265.
    const std::vector<uint8_t> sps = {0x42,0x01,0x01,0x02,0x20,0x00,0x00,0x03,0x00,0x90,0x00,0x00,0x03,0x00,0x00,0x03,0x00,0x3c,0xa0,0x0a,0x08,0x0c,0x1f,0x3b,0x65,0x95,0x95,0x29,0x30,0xbc,0x05,0xa8,0x48,0x80,0x48,0x20,0x00,0x00,0x03,0x00,0x20,0x00,0x00,0x03,0x03,0x01};
    std::vector<uint8_t> codes = {0, 0, 0, 1, 0x40, 1, 9, 0, 0, 1};
    codes.insert(codes.end(), sps.begin(), sps.end());
    CHECK(player::hevc_transfer(codes.data(), codes.size()) == 16);
    codes.insert(codes.end(), {0, 0, 0, 1, 0x44, 1, 3});
    CHECK(player::hevc_transfer(codes.data(), codes.size()) == 16);
    std::vector<uint8_t> record(23);
    record[0] = 1, record[22] = 2;
    record.insert(record.end(), {0x20, 0, 1, 0, 2, 0x40, 1, 0x21, 0, 1, 0, static_cast<uint8_t>(sps.size())});
    record.insert(record.end(), sps.begin(), sps.end());
    CHECK(player::hevc_transfer(record.data(), record.size()) == 16);
    CHECK(player::hevc_transfer(nullptr, 0) == 2);

    // What x265 does not write: lists of pictures told as changes of the one before.
    std::vector<bool> bits;
    const auto put = [&](uint32_t v, int n) { while (n-- > 0) bits.push_back(v >> n & 1); };
    const auto ue = [&](uint32_t v) { int n = 0; while ((v + 1) >> (n + 1)) ++n; put(0, n); put(v + 1, n + 1); };
    put(1, 8);  // one layer
    for (int i = 0; i < 12; ++i) put(0xFF, 8);
    ue(0), ue(1), ue(320), ue(180), put(0, 1), ue(2), ue(2), ue(4), put(1, 1);
    for (int i = 0; i < 9; ++i) ue(i % 3);
    put(0, 1), put(0, 2), put(0, 1);
    ue(3);
    ue(2), ue(1), ue(0), put(1, 1), ue(1), put(1, 1), ue(1), put(1, 1);  // -1, -3 and 2
    put(1, 1), put(1, 1), ue(0);  // by -1: with -1 itself, 4 pictures
    for (int i = 0; i < 4; ++i) put(1, 1);
    put(1, 1), put(0, 1), ue(0);  // by +1: one becomes the picture itself and goes
    for (int i = 0; i < 5; ++i) i == 1 ? put(1, 2) : put(1, 1);
    put(1, 1), ue(1), put(5, 8), put(1, 1);  // one far away
    put(0, 2), put(1, 1), put(1, 1), put(255, 8), put(9, 32), put(1, 1), put(0, 1);
    put(1, 1), put(5, 3), put(0, 1), put(1, 1), put(9, 8), put(18, 8), put(9, 8), put(1, 8);
    std::vector<uint8_t> written = {0, 0, 1, 0x42, 1};
    int zeros = 0;
    for (size_t i = 0; i + 8 <= bits.size(); i += 8) {
        uint8_t v = 0;
        for (size_t k = 0; k < 8; ++k) v = static_cast<uint8_t>(v << 1 | (bits[i + k] ? 1 : 0));
        if (zeros >= 2 && v <= 3) written.push_back(3), zeros = 0;
        written.push_back(v);
        zeros = v ? 0 : zeros + 1;
    }
    CHECK(player::hevc_transfer(written.data(), written.size()) == 18);

    // Damaged ones end, whatever they say.
    std::mt19937 rng(9);
    for (const auto& good : {codes, record, written})
        for (int round = 0; round < 20000; ++round) {
            std::vector<uint8_t> bad(good.begin(), good.begin() + static_cast<long>(round % 2 ? good.size() : rng() % good.size()));
            for (int i = 0; i < 3 && !bad.empty(); ++i) bad[rng() % bad.size()] = static_cast<uint8_t>(rng());
            const int transfer = player::hevc_transfer(bad.data(), bad.size());
            CHECK(transfer >= 0 && transfer <= 255);
        }
}

void test_packed() {
    // Written by zlib: codes of its own, fixed codes, stored, empty.
    const std::pair<std::vector<uint8_t>, std::vector<uint8_t>> kStreams[] = {
        {{102,105,108,109,32,108,111,110,103,44,32,116,104,101,32,105,115,32,116,104,101,32,0,128,0,128,0,128,0,128,102,105,108,109,32,116,104,101,32,0,128,116,104,101,32,0,128,0,128,108,111,110,103,44,32,116,104,101,32,0,128,105,115,32,102,105,108,109,32,108,111,110,103,44,32,116,104,101,32,105,115,32,116,104,101,32,116,104,101,32,116,104,101,32,108,111,110,103,44,32,116,104,101,32,0,128,102,105,108,109,32,0,128,116,104,101,32,108,111,110,103,44,32,102,105,108,109,32,0,128,0,128,108,111,110,103,44,32,102,105,108,109,32,105,115,32,102,105,108,109,32,102,105,108,109,32,0,128,105,115,32,116,104,101,32,0,128,108,111,110,103,44,32,116,104,101,32,102,105,108,109,32,105,115,32,116,104,101,32,105,115,32,108,111,110,103,44,32,0,128,108,111,110,103,44,32,102,105,108,109,32,105,115,32,105,115,32,108,111,110,103,44,32,0,128,108,111,110,103,44,32,0,128,108,111,110,103,44,32,116,104,101,32,0,128,102,105,108,109,32,0,128,0,128,102,105,108,109,32,105,115,32,108,111,110,103,44,32,105,115,32,116,104,101,32,0,128,108,111,110,103,44,32,116,104,101,32,102,105,108,109,32,108,111,110,103,44,32,0,128,105,115,32,0,128,116,104,101,32,0,128,116,104,101,32,105,115,32,108,111,110,103,44,32,108,111,110,103,44,32,108,111,110,103,44,32,0,128,102,105,108,109,32,102,105,108,109,32,108,111,110,103,44,32,102,105,108,109,32,116,104,101,32,102,105,108,109,32,108,111,110,103,44,32,108,111,110,103,44,32,102,105,108,109,32,0,128,108,111,110,103,44,32,105,115,32,108,111,110,103,44,32,105,115,32,0,128,105,115,32,108,111,110,103,44,32,108,111,110,103,44,32,116,104,101,32,0,128,108,111,110,103,44,32,102,105,108,109,32,108,111,110,103,44,32,108,111,110,103,44,32,102,105,108,109,32,0,128,116,104,101,32,0,128,105,115,32,108,111,110,103,44,32,108,111,110,103,44,32,102,105,108,109,32}, {120,218,117,81,219,17,128,32,12,99,20,6,112,45,81,238,80,63,116,0,70,7,219,166,20,145,227,120,37,33,233,149,16,211,225,211,117,110,139,127,246,213,199,155,54,151,121,132,151,101,0,112,211,186,92,213,225,247,61,166,21,147,146,125,24,22,0,150,116,133,163,112,90,78,51,130,76,210,152,248,122,12,68,95,183,38,67,207,228,44,13,22,149,71,31,186,116,187,138,167,121,167,61,52,88,215,0,13,215,3,69,89,165,45,107,102,163,95,50,112,5,120,222,159,3}},
        {{97,98,99,97,98,99,97,98,99,97,98,99}, {120,1,75,76,74,78,132,33,0,29,224,4,153}},
        {{115,116,111,114,101,100}, {120,1,1,6,0,249,255,115,116,111,114,101,100,9,60,2,146}},
        {{}, {120,156,3,0,0,0,0,1}},
    };
    std::mt19937 rng(10);
    std::vector<uint8_t> out;
    for (const auto& [plain, packed] : kStreams) {
        CHECK(player::zlib_unpack(packed.data(), packed.size(), out) && out == plain);
        CHECK(plain.empty() || !player::zlib_unpack(packed.data(), packed.size(), out, plain.size() - 1));
        for (size_t n = 0; n < packed.size(); ++n) CHECK(!player::zlib_unpack(packed.data(), n, out));
        for (int round = 0; round < 5000; ++round) {
            auto bad = packed;
            bad[2 + rng() % (bad.size() - 2)] = static_cast<uint8_t>(rng());
            if (player::zlib_unpack(bad.data(), bad.size(), out, 1 << 16)) CHECK(out == plain);
        }
    }
    CHECK(!player::zlib_unpack(nullptr, 0, out));
}

void test_subtitle_pictures() {
    // A field of 4 x 2 pixels at 10, 20 on a screen of 100 x 50, cut to its last three columns.
    std::vector<uint8_t> set = {0x16, 0, 27, 0, 100, 0, 50, 0x10, 0, 1, 0x80, 0, 7, 1, 0, 5, 0, 0x80, 0, 10, 0, 20, 0, 1, 0, 0, 0, 3, 0, 9,
                                0x14, 0, 12, 7, 0, 1, 235, 128, 128, 255, 2, 16, 128, 128, 128,
                                0x15, 0, 23, 0, 5, 0, 0xC0, 0, 0, 16, 0, 4, 0, 2, 1, 1, 0, 0x82, 2, 0, 0, 0, 0x01, 0, 0x83, 1,
                                0x80, 0, 0};
    player::PgsDecoder decoder;
    std::shared_ptr<const player::SubtitlePicture> picture;
    CHECK(decoder.decode(set.data(), set.size(), picture) && picture && picture->parts.size() == 1);
    const auto& part = picture->parts[0];
    CHECK(part.x == 10 && part.y == 20 && part.w == 3 && part.h == 2);
    CHECK((part.pixels == std::vector<uint8_t>{1, 2, 2, 1, 1, 1}));
    CHECK(picture->colors[1] == 0xFFFFFFFF && picture->colors[2] == 0x80000000 && picture->colors[3] >> 24 == 0);

    // Over what is there: whole, half, twice as large, and past every edge.
    std::vector<uint32_t> pixels(20 * 20, 0xFF6432C8);
    ui::Canvas canvas(pixels.data(), 20, 20, 20);
    canvas.indexed(2, 2, 3, 2, part.pixels.data(), 3, 2, picture->colors.data());
    CHECK(pixels[2 * 20 + 2] == 0xFFFFFFFF && pixels[2 * 20 + 3] == 0xFF321964 && pixels[2 * 20 + 5] == 0xFF6432C8);
    canvas.indexed(-3, -1, 6, 4, part.pixels.data(), 3, 2, picture->colors.data());
    canvas.indexed(18, 19, 30, 20, part.pixels.data(), 3, 2, picture->colors.data());
    CHECK(pixels[19 * 20 + 19] == 0xFFFFFFFF);
    // At half its size every pixel is the middle of four.
    const uint8_t four[4] = {1, 0, 0, 1};
    canvas.indexed(10, 10, 1, 1, four, 2, 2, picture->colors.data());
    CHECK(pixels[10 * 20 + 10] == 0xFFB299E4);

    // Nothing with a picture stays when the next set comes.
    std::vector<player::Cue> cues;
    player::Cue cue;
    cue.start_us = 10, cue.end_us = 1000, cue.picture = picture, cue.ends_pictures = true;
    player::add_cue(cues, cue);
    cue.start_us = 50, cue.picture = nullptr;
    player::add_cue(cues, cue);
    CHECK(cues.size() == 1 && player::picture_at(cues, 49) && !player::picture_at(cues, 50) && !player::picture_at(cues, 9));
    CHECK(player::text_at(cues, 20).empty());
    auto large = std::make_shared<player::SubtitlePicture>();
    large->parts.push_back({0, 0, 1 << 10, 10 << 10, std::vector<uint8_t>(10 << 20)});
    for (int i = 0; i < 6; ++i) {
        cue.start_us = 100 + i, cue.picture = large;
        player::add_cue(cues, cue);
    }
    CHECK(cues.size() == 3 && player::picture_at(cues, 105));

    std::mt19937 rng(11);
    for (int round = 0; round < 20000; ++round) {
        auto bad = set;
        for (int i = 0; i < 3; ++i) bad[rng() % bad.size()] = static_cast<uint8_t>(rng());
        if (round % 2) bad.resize(rng() % bad.size());
        if (round % 50 == 0) decoder.reset();
        if (!decoder.decode(bad.data(), bad.size(), picture) || !picture || round % 20) continue;
        std::vector<uint32_t> screen(192 * 108);
        ui::Canvas small(screen.data(), 192, 108, 192);
        app::draw_subtitle_picture(small, *picture, 100);
    }

    // A full stop written before the Arabic text belongs after it.
    const std::string word = "\u0645\u0639";
    CHECK(player::plain_text("a\n." + word) == "a\n" + word + "." && player::plain_text("!\u061F " + word) == word + "\u061F!");
    CHECK(player::plain_text("\u202B." + word + "\u202C") == "\u202B" + word + ".\u202C");
    for (const std::string& same : {word + ".", "..." + word, "- " + word, std::string(".net"), "." + word + ".", std::string("..."), std::string(".5")})
        CHECK(player::plain_text(same) == same);

    // Up or down.
    const auto styles = player::parse_ass_header("PlayResY: 1000\r\n[V4 Styles]\r\nFormat: Name, Alignment\r\nStyle: A, 6\r\nStyle: B,2\r\n");
    const auto top = [&](const char* style, const char* text) {
        player::Cue c;
        player::read_ass(std::string("1,0,") + style + ",,0,0,0,," + text, styles, c);
        return c.top;
    };
    CHECK(styles.height == 1000 && top("A", "x") && !top("B", "x") && top("B", "{\\an8}x") && !top("A", "{\\an2}x") && !top("C", "x"));
    CHECK(top("B", "{\\pos(5,300)}x") && !top("A", "{\\pos(5,900)}x"));
    const auto vtt = player::parse_subtitles("WEBVTT\n\n00:01.000 --> 00:02.000 line:10%\na\n\n00:01.000 --> 00:02.000 line:90%\nb\n\n"
                                             "00:01.000 --> 00:02.000 line:-1\nc\n");
    CHECK(player::text_at(vtt, 1500000, true) == "a" && player::text_at(vtt, 1500000) == "b\nc");
}

// A subtitle of a DVD, by hand: 8 by 4 at (100, 200), and broken ones.
void test_vobsub() {
    // Even lines: 8 of colour 1; 3 of colour 0, then colour 2 to the end. Odd: colour 3 to the end; the same.
    const std::vector<uint8_t> top{0x21, 0xC0, 0x00, 0x20}, bottom{0x00, 0x03, 0x00, 0x03};
    std::vector<uint8_t> packet{0, 0, 0, 0};
    packet.insert(packet.end(), top.begin(), top.end());
    packet.insert(packet.end(), bottom.begin(), bottom.end());
    const size_t first = packet.size(), second = first + 4 + 3 + 3 + 7 + 5 + 2;
    const std::vector<uint8_t> commands{0, 9, 0, static_cast<uint8_t>(second), 3, 0x32, 0x10, 4, 0xFF, 0x80, 5, 0x06, 0x40, 0x6B, 0x0C, 0x80, 0xCB,
                                        6, 0, 4, 0, 8, 1, 0xFF};
    packet.insert(packet.end(), commands.begin(), commands.end());
    CHECK(packet.size() == second);
    packet.insert(packet.end(), {0, 90, 0, static_cast<uint8_t>(second), 2, 0xFF});
    packet[1] = static_cast<uint8_t>(packet.size());
    packet[3] = static_cast<uint8_t>(first);

    player::VobsubDecoder decoder;
    decoder.open("# text\nsize: 720x480\norg: 0, 0\npalette: 000000, 0000ff, 00ff00, ff0000, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0\n", 0, 0, false);
    std::shared_ptr<const player::SubtitlePicture> picture;
    int64_t from = 0, to = 0;
    CHECK(decoder.decode(packet.data(), packet.size(), picture, from, to) && picture && picture->parts.size() == 1);
    CHECK(from == 102400 && to == 1024000);
    const auto& p = picture->parts.at(0);
    CHECK(p.x == 100 && p.y == 200 && p.w == 8 && p.h == 4 && picture->width == 720 && picture->height == 480 && picture->shape_w == 4);
    CHECK((p.pixels == std::vector<uint8_t>{1, 1, 1, 1, 1, 1, 1, 1, 3, 3, 3, 3, 3, 3, 3, 3, 0, 0, 0, 2, 2, 2, 2, 2, 3, 3, 3, 3, 3, 3, 3, 3}));
    CHECK(picture->colors[0] == 0x00000000 && picture->colors[1] == 0x880000FF && picture->colors[2] == 0xFF00FF00 && picture->colors[3] == 0xFFFF0000);

    // It never reads outside, whatever the packet says (this runs with the sanitizers, too).
    uint32_t random = 7;
    for (int n = 0; n < 200000; ++n) {
        std::vector<uint8_t> broken(packet);
        for (int k = 0; k < 1 + n % 4; ++k) {
            random = random * 1103515245 + 12345;
            broken[(random >> 8) % broken.size()] = static_cast<uint8_t>(random >> 24);
        }
        if (n % 5 == 0) broken.resize((random >> 12) % broken.size());
        // Large ones take time and say nothing new.
        if (!decoder.decode(broken.data(), broken.size(), picture, from, to)) continue;
        for (const auto& part : picture->parts) CHECK(part.w > 0 && part.h > 0 && part.x + part.w <= picture->width && part.y + part.h <= picture->height);
    }
    decoder.open("size: 99999999x-3\npalette:", 0, 0, true);
    CHECK(decoder.decode(packet.data(), packet.size(), picture, from, to) && picture->width == 720 && picture->colors[1] == 0x88FFFFFF);
}

// The server inside the application, spoken to with plain sockets.
struct Bytes : player::ByteSource {
    explicit Bytes(size_t n) : data(n) { for (size_t i = 0; i < n; ++i) data[i] = static_cast<uint8_t>(i * 31 + i / 251); }
    uint64_t size() const override { return data.size(); }
    int32_t read(uint64_t at, uint8_t* out, uint32_t size) override {
        while (waits && !cancelled) platform::sleep_us(1000);
        if (cancelled) return -1;
        const auto n = static_cast<uint32_t>(std::min<uint64_t>(size, data.size() - at));
        std::memcpy(out, data.data() + at, n);
        return static_cast<int32_t>(n);
    }
    void cancel() override { cancelled = true; }
    std::vector<uint8_t> data;
    std::atomic<bool> waits{false}, cancelled{false};
};

struct Visitor {
    explicit Visitor(uint16_t port) : s(server::open_socket(true)) { CHECK(server::connect_to(s, server::kLoopback, port) >= 0); }
    ~Visitor() { server::close_socket(s); }
    void say(const std::string& text) { server::send_some(s, text.data(), text.size()); }
    bool more() {
        char chunk[4096];
        const int64_t n = server::receive(s, chunk, sizeof chunk);
        if (n > 0) got.append(chunk, static_cast<size_t>(n));
        return n > 0;
    }
    // One answer; the body as long as the head says, unless it has none.
    bool hear(std::string& head, std::string& body, bool has_body = true) {
        size_t end;
        while ((end = got.find("\r\n\r\n")) == std::string::npos)
            if (!more()) return false;
        head = got.substr(0, end + 4);
        got.erase(0, end + 4);
        const size_t length = has_body ? std::strtoul(head.c_str() + head.find("Content-Length: ") + 16, nullptr, 10) : 0;
        while (got.size() < length)
            if (!more()) return false;
        body = got.substr(0, length);
        got.erase(0, length);
        return true;
    }
    int s;
    std::string got;
};

void test_local_server() {
    using namespace server;
    uint64_t a = 0, b = 0;
    CHECK(parse_range("bytes=0-0", 10, a, b) == server::Range::Part && a == 0 && b == 0);
    CHECK(parse_range("bytes=4-", 10, a, b) == server::Range::Part && a == 4 && b == 9);
    CHECK(parse_range("Bytes=4-99", 10, a, b) == server::Range::Part && a == 4 && b == 9);
    CHECK(parse_range("bytes=-3", 10, a, b) == server::Range::Part && a == 7 && b == 9);
    CHECK(parse_range("bytes=-30", 10, a, b) == server::Range::Part && a == 0 && b == 9);
    for (const char* none : {"bytes=10-", "bytes=-0", "bytes=99-100"}) CHECK(parse_range(none, 10, a, b) == server::Range::Impossible);
    CHECK(parse_range("bytes=0-", 0, a, b) == server::Range::Impossible);
    for (const char* odd : {"", "bytes=", "bytes=-", "bytes=5-2", "bytes=1-2,4-5", "bytes=a-b", "items=1-2", "bytes=99999999999999999999-"})
        CHECK(parse_range(odd, 10, a, b) == server::Range::Whole && a == 0 && b == 9);
    server::Request r;
    CHECK(parse_request("GET /stream/1?x=y HTTP/1.1\r\nRANGE:  bytes=1-2 \r\n\r\n", r) && r.path == "/stream/1" && r.range == "bytes=1-2" && r.keep);
    CHECK(parse_request("GET / HTTP/1.0\r\n\r\n", r) && !r.keep);
    for (const char* bad : {"", "\r\n\r\n", "GET\r\n\r\n", "GET / HTTP/2\r\n\r\n", "GET x HTTP/1.1\r\n\r\n", "GET / HTTP/1.1\r\nno colon\r\n\r\n",
                            "GET / HTTP/1.1\r\nContent-Length: 5\r\n\r\n"})
        CHECK(!parse_request(bad, r));

    LocalServer local;
    CHECK(local.start());
    const auto film = std::make_shared<Bytes>(700001);
    const std::string address = local.add(film), path = address.substr(local.address().size());
    const std::string all(film->data.begin(), film->data.end());
    std::string head, body;
    {
        // All on one connection, the last two sent together.
        Visitor v(local.port());
        v.say("GET /health HTTP/1.1\r\n\r\n");
        CHECK(v.hear(head, body) && head.find(" 200 ") != std::string::npos && body.find("\"streams\":1") != std::string::npos);
        v.say("GET " + path + " HTTP/1.1\r\n\r\n");
        CHECK(v.hear(head, body) && head.find(" 200 ") != std::string::npos && body == all);
        v.say("GET " + path + " HTTP/1.1\r\nRange: bytes=130000-400000\r\n\r\n");
        CHECK(v.hear(head, body) && head.find(" 206 ") != std::string::npos && body == all.substr(130000, 270001));
        CHECK(head.find("Content-Range: bytes 130000-400000/700001") != std::string::npos);
        v.say("HEAD " + path + " HTTP/1.1\r\n\r\n");
        CHECK(v.hear(head, body, false) && head.find("Content-Length: 700001") != std::string::npos);
        v.say("GET " + path + " HTTP/1.1\r\nRange: bytes=700001-\r\n\r\n");
        CHECK(v.hear(head, body) && head.find(" 416 ") != std::string::npos && head.find("bytes */700001") != std::string::npos);
        v.say("GET /stream/77 HTTP/1.1\r\n\r\nGET /status/1 HTTP/1.1\r\nConnection: close\r\n\r\n");
        CHECK(v.hear(head, body) && head.find(" 404 ") != std::string::npos);
        CHECK(v.hear(head, body) && body.find("\"requests\":4") != std::string::npos && !v.more());
    }
    for (const std::string& bad : {std::string("POST / HTTP/1.1\r\n\r\n"), std::string("nonsense\r\n\r\n"), "GET / HTTP/1.1\r\nx: " + std::string(20000, 'x')}) {
        Visitor v(local.port());
        v.say(bad);
        while (v.more()) {}
        CHECK(v.got.compare(0, 10, "HTTP/1.1 4") == 0 || v.got.empty());  // a reset may overtake the answer
    }
    {
        // Readers that hang up in the middle, more of them than may be there at a time.
        for (int i = 0; i < 40; ++i) {
            Visitor v(local.port());
            v.say("GET " + path + " HTTP/1.1\r\n\r\n");
            if (i % 2) v.more();
        }
        for (int i = 0; i < 200 && local.stats().connections > 0; ++i) platform::sleep_us(5000);
        std::vector<std::unique_ptr<Visitor>> crowd;
        for (int i = 0; i < 20; ++i) crowd.push_back(std::make_unique<Visitor>(local.port()));
        for (int i = 0; i < 200 && local.stats().refused < 4; ++i) platform::sleep_us(5000);
        CHECK(local.stats().refused >= 4 && local.stats().connections <= 16);
        crowd.clear();
        for (int i = 0; i < 200 && local.stats().connections > 0; ++i) platform::sleep_us(5000);
        Visitor v(local.port());
        v.say("GET /health HTTP/1.1\r\n\r\n");
        CHECK(v.hear(head, body));
    }
    {
        // A film that is taken away ends the reading, also of one that waits.
        const auto slow = std::make_shared<Bytes>(1000);
        slow->waits = true;
        const std::string other = local.add(slow);
        Visitor v(local.port());
        v.say("GET " + other.substr(local.address().size()) + " HTTP/1.1\r\n\r\n");
        platform::sleep_us(20 * 1000);
        local.remove(other);
        CHECK(!v.hear(head, body));
        // stop() does not wait for the slow, nor for the silent.
        slow->cancelled = false;
        const std::string again = local.add(slow);
        Visitor waiting(local.port()), silent(local.port());
        waiting.say("GET " + again.substr(local.address().size()) + " HTTP/1.1\r\n\r\n");
        platform::sleep_us(20 * 1000);
        const uint64_t from = platform::now_us();
        local.stop();
        CHECK(platform::now_us() - from < 1000 * 1000);
        CHECK(!waiting.hear(head, body) && !silent.more());
    }
    for (int i = 0; i < 20; ++i) CHECK(local.start());
    const uint32_t own = network_address();
    if (own != 0 && own != kLoopback) CHECK(!is_open(own, local.port()));
    CHECK(is_open(kLoopback, local.port()));
    local.stop();
    const Capacity c = measure_capacity(100);
    CHECK(c.connections == 100 && c.answered == 100 && c.no_waiting && c.datagrams && c.stopped_by.empty());
}

void test_expected_pieces() {
    using server::PieceBuffer;
    const Bytes film(100 * 1000);
    uint8_t out[10];
    PieceBuffer::Job job;
    const auto next = [&](PieceBuffer& b, bool good = true) -> int {
        if (!b.take(job, 0)) return -1;
        b.finish(job, good);
        return static_cast<int>(job.piece);
    };
    PieceBuffer b(film.size(), 1000, 8);
    b.expect(98500, 1500);
    CHECK(next(b) == -1);  // nobody reads yet
    b.read_soon(0, out, 10, 1);
    CHECK(next(b) == 0 && next(b) == 1 && next(b, false) == 98 && next(b) == 98 && next(b) == 99 && next(b) == -1);  // after what is read on
    CHECK(b.read_soon(98500, out, 10, 1) == 10 && b.stats().waits == 1);  // nobody waited for it
    // A wrong guess does not hold its place for ever.
    PieceBuffer wrong(film.size(), 1000, 8);
    wrong.expect(99000, 1000);
    for (int i = 0; i < 40; ++i) {
        while (next(wrong) >= 0) {}
        CHECK(i == 0 || wrong.read_soon(static_cast<uint64_t>(i) * 1000, out, 10, 50) == 10);
        if (i == 0) wrong.read_soon(0, out, 10, 1);
    }
    CHECK(wrong.read_soon(99000, out, 10, 1) == -1);
    PieceBuffer few(film.size(), 1000, 6);
    few.expect(99000, 1000);
    few.read_soon(0, out, 10, 1);
    CHECK(next(few) == 0 && next(few) == 1 && next(few) == -1);
}

// What a large read wants comes before what follows it.
void test_large_read() {
    using server::PieceBuffer;
    const Bytes film(100 * 1000);
    PieceBuffer b(film.size(), 1000, 16);
    std::vector<uint8_t> out(40 * 1000);
    std::atomic<bool> good{false};
    platform::Thread reader;
    CHECK(reader.start("reader", 65536, [&] { good = b.read(500, out.data(), 40 * 1000) == 40 * 1000 && std::memcmp(out.data(), &film.data[500], out.size()) == 0; }));
    PieceBuffer::Job job;
    uint64_t largest = 0;
    for (int i = 0; i < 41; ++i) {
        CHECK(b.take(job, 2000));
        largest = std::max(largest, job.piece);
        CHECK(job.piece == static_cast<uint64_t>(i));
        std::memcpy(job.place, &film.data[job.piece * 1000], job.size);
        b.finish(job, true);
    }
    reader.join();
    CHECK(good && largest == 40);
}

void test_piece_buffer() {
    using namespace server;
    using Job = PieceBuffer::Job;
    const auto film = std::make_shared<Bytes>(100 * 1000 + 7);  // 101 pieces, the last has 7 bytes
    const auto fill = [&](PieceBuffer& b, const Job& job) {
        std::memcpy(job.place, &film->data[job.piece * 1000], job.size);
        b.finish(job, true);
    };
    uint8_t out[5000];
    {
        // One after another, without threads: read_soon() with 1 ms only asks.
        PieceBuffer b(film->size(), 1000, 8);
        Job job, other;
        CHECK(!b.take(job, 0));  // nobody has asked for anything
        CHECK(b.read_soon(0, out, 10, 1) == -1 && b.take(job, 0) && job.piece == 0 && job.size == 1000);
        CHECK(b.read_soon(0, out, 10, 1) == -1);  // hidden until it is complete
        b.finish(job, false);
        CHECK(b.read_soon(0, out, 10, 1) == -1 && b.take(job, 0) && job.piece == 0);  // spoiled: again
        fill(b, job);
        CHECK(b.read_soon(0, out, 10, 1) == 10 && std::memcmp(out, film->data.data(), 10) == 0);
        // Reading on brings more in advance, but never more than there is room for.
        uint32_t most = 0;
        for (uint64_t at = 0; at + 500 <= 60000; at += 500) {
            while (b.take(job, 0)) fill(b, job);
            CHECK(b.read_soon(at, out, 500, 1) == 500 && std::memcmp(out, &film->data[at], 500) == 0);
            most = std::max(most, b.stats().held);
        }
        CHECK(most == 8 && b.stats().waits == 3 && b.stats().fetched <= 70);
        {
            // After a jump what comes next there is needed sooner than the rest of the old place.
            PieceBuffer d(film->size(), 1000, 16);
            Job left, here, next;
            CHECK(d.read_soon(0, out, 10, 1) == -1 && d.take(here, 0) && d.take(left, 0) && left.piece == 1);
            CHECK(d.order(left) > 0 && !d.take_before(next, d.order(left)));  // nothing is sooner
            CHECK(d.read_soon(50000, out, 10, 1) == -1 && d.take(here, 0) && here.piece == 50);
            CHECK(d.take_before(next, d.order(left)) && next.piece == 51);
            CHECK(d.order(here) < d.order(next) && d.order(next) < d.order(left));
        }
        // A jump: what is being fetched there is given up as soon as somebody waits elsewhere.
        std::vector<Job> old;
        PieceBuffer c(film->size(), 1000, 4);
        CHECK(c.read_soon(0, out, 1, 1) == -1);
        while (c.take(other, 0)) old.push_back(other);
        CHECK(!old.empty() && c.wanted(old[0]));
        const uint64_t last = film->size() - 7;
        platform::Thread reader;
        std::atomic<int> got{0};
        CHECK(reader.start("reader", 65536, [&] { got = c.read_soon(last, out, 100, 5000); }));
        CHECK(c.take(job, 2000) && job.piece == 100 && job.size == 7);
        fill(c, job);
        reader.join();
        CHECK(got == 7 && std::memcmp(out, &film->data[last], 7) == 0);
        CHECK(c.read_soon(film->size(), out, 1, 1) == 0);
        for (const Job& j : old) c.finish(j, false);
    }
    {
        // Many readers, broken pieces, less memory than film. Each byte has to be right.
        PieceBuffer b(film->size(), 1000, 9);
        PretendSwarm swarm(b, *film, 1000, {0, 0, 7});
        CHECK(swarm.start());
        platform::Thread readers[4];
        std::atomic<int> wrong{0};
        for (int r = 0; r < 4; ++r)
            CHECK(readers[r].start("reader", 65536, [&, r] {
                std::mt19937 rng(static_cast<unsigned>(r));
                std::vector<uint8_t> mine(5000);
                uint64_t at = 0;
                for (int i = 0; i < 400; ++i) {
                    if (i % 20 == 0) at = rng() % film->size();
                    const auto want = static_cast<uint32_t>(std::min<uint64_t>(1 + rng() % mine.size(), film->size() - at));
                    if (want == 0 || b.read(at, mine.data(), want) != static_cast<int32_t>(want) || std::memcmp(mine.data(), &film->data[at], want) != 0) wrong += want != 0;
                    at += want;
                }
            }));
        for (auto& r : readers) r.join();
        const auto s = b.stats();
        CHECK(wrong == 0 && s.spoiled > 0 && s.held <= s.places && s.places == 9);
        // Through the server, twice at the same time.
        LocalServer local;
        const auto shared = std::shared_ptr<player::ByteSource>(&b, [](player::ByteSource*) {});
        CHECK(local.start());
        const std::string path = local.add(shared).substr(local.address().size());
        Visitor v(local.port()), w(local.port());
        std::string head, body;
        for (Visitor* one : {&v, &w}) one->say("GET " + path + " HTTP/1.1\r\n\r\n");
        for (Visitor* one : {&v, &w}) CHECK(one->hear(head, body) && body == std::string(film->data.begin(), film->data.end()));
        local.stop();
        CHECK(b.read(0, out, 1) == -1);  // the server has ended it
    }
    {
        // The network goes away and comes back; nobody who waits is forgotten.
        PieceBuffer b(film->size(), 1000, 8);
        PretendSwarm swarm(b, *film, 1000, {});
        swarm.cut(0, 400);
        CHECK(swarm.start());
        CHECK(b.read_soon(50000, out, 100, 50) == -1);
        CHECK(b.read(50000, out, 5000) == 5000 && std::memcmp(out, &film->data[50000], 5000) == 0);
        CHECK(swarm.held_up_ms() > 200 && b.stats().longest_wait_ms > 200);
        // Ending it does not wait for the network.
        swarm.cut(0, 60000);
        platform::Thread reader;
        std::atomic<int> got{0};
        CHECK(reader.start("reader", 65536, [&] { got = b.read(0, out, 100); }));
        platform::sleep_us(30 * 1000);
        const uint64_t from = platform::now_us();
        b.cancel();
        reader.join();
        swarm.stop();
        CHECK(got == -1 && platform::now_us() - from < 1000 * 1000);
    }
}

void test_torrent_parts() {
    using namespace torrent;
    const auto hex = [](const std::string& text) {
        std::string out;
        char two[3];
        for (const uint8_t b : sha1(text.data(), text.size())) std::snprintf(two, sizeof two, "%02x", b), out += two;
        return out;
    };
    CHECK(hex("") == "da39a3ee5e6b4b0d3255bfef95601890afd80709" && hex("abc") == "a9993e364706816aba3e25717850c26c9cd0d89d");
    CHECK(hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") == "84983e441c3bd26ebaae4aa1f95129e5e54670f1");
    CHECK(hex(std::string(1000000, 'a')) == "34aa973cd4c4daa4f61eeb2bdbad27316534016f");
    Hash h;
    CHECK(parse_hash("DA39a3ee5e6b4b0d3255bfef95601890afd80709", h) && h[0] == 0xDA && h[19] == 0x09);
    CHECK(!parse_hash("da39", h) && !parse_hash(std::string(40, 'g'), h));

    Value v;
    CHECK(torrent::parse("d1:ai-5e1:bl2:xyi7eee rest", v) == 21 && v["a"].number == -5 && v["b"].list.size() == 2 && v["b"].list[0].text == "xy");
    CHECK(v["none"].number_or(3) == 3 && v["a"]["deeper"].number_or(4) == 4);
    for (const char* bad : {"", "i", "ie", "i1", "i1x", "5:abc", "-1:a", "l", "li1e", "d1:a", "di1ei2ee", "x", "99999999999999999999:a"}) CHECK(torrent::parse(bad, v) == 0);
    CHECK(torrent::parse(std::string(100000, 'l'), v) == 0);  // neither the stack
    CHECK(torrent::parse("l" + std::string(1000000, 'l'), v) == 0);
    std::string many = "l";
    for (int i = 0; i < 300000; ++i) many += "le";
    CHECK(torrent::parse(many + "e", v) == 0);  // nor the memory runs out

    Info info;
    std::string error;
    const std::string two = "12:piece lengthi16384e6:pieces40:" + std::string(40, 'h') + "e";
    CHECK(parse_info("d5:filesld6:lengthi100e4:pathl1:a5:b.txteed6:lengthi20000e4:pathl5:c.MKVeee4:name1:n" + two, info, error));
    CHECK(info.size == 20100 && info.files[0].path == "a/b.txt" && info.files[1].offset == 100 && info.hashes.size() == 2);
    CHECK(choose_file(info, -1) == 1 && choose_file(info, 0) == 0 && choose_file(info, 9) == 1);
    CHECK(!parse_info("d6:lengthi99999e4:name1:n" + two, info, error));      // too few checksums
    CHECK(!parse_info("d6:lengthi-1e4:name1:n" + two, info, error) && !parse_info("d6:lengthi0e4:name1:n" + two, info, error));
    CHECK(!parse_info("d4:name1:n12:piece lengthi16384ee", info, error) && error.find("v2") != std::string::npos);
    CHECK(parse_info("d6:lengthi20000e4:name5:a.txt" + two, info, error) && choose_file(info, -1) == -1);

    std::vector<Address> peers;
    uint32_t interval = 0;
    CHECK(parse_answer(std::string("d8:intervali900e5:peers12:\x01\x02\x03\x04\x1a\xe1\x05\x06\x07\x08\x00\x50" "e", 39), peers, interval));
    CHECK(interval == 900 && peers.size() == 2 && peers[0].host == 0x01020304 && peers[0].port == 6881 && peers[1].port == 80);
    peers.clear();
    CHECK(parse_answer("d5:peersld2:ip7:1.2.3.44:porti99eeee", peers, interval) && peers.size() == 1 && peers[0].host == 0x01020304 && peers[0].port == 99);
    // The address the core makes of a torrent.
    Source link;
    const std::string hash = "0123456789abcdef012345678901234567890123";
    CHECK(is_link("torrent:x") && !is_link("https://torrent:x/") && !is_link(""));
    CHECK(parse_link("torrent:" + hash + "/3?tr=tracker%3Audp%3A%2F%2Fa.b%3A1%2Fx%3Fk%3D1%26l&tr=dht%3A" + hash, link));
    CHECK(link.file == 3 && link.hash[0] == 0x01 && link.trackers == std::vector<std::string>{"tracker:udp://a.b:1/x?k=1&l"});
    CHECK(parse_link("torrent:" + hash + "/-1?", link) && link.file == -1 && link.trackers == kPublicTrackers);
    CHECK(parse_link("torrent:" + hash + "/0?tr=%&tr=%4&tr=http://t/%zz", link) && link.trackers == std::vector<std::string>{"http://t/%zz"});
    for (const std::string& bad : std::vector<std::string>{hash + "/1?", "torrent:" + hash, "torrent:" + hash + "?x/1", "torrent:12/1?", "torrent:" + hash + "/", "torrent:" + hash + "/1x?", "torrent:" + hash + "/-2?"})
        CHECK(!parse_link(bad, link));
    Stats s;
    CHECK(status_text(s) == "Looking for people who share it...");
    s.known = 12;
    CHECK(status_text(s) == "12 people found, connecting...");
    s.state = State::Ready, s.connected = 3, s.giving = 1, s.bytes_a_second = 1.26e6;
    CHECK(status_text(s) == "1 person shares it with you, 1.3 MB a second");
    CHECK(status_text(s, 1.5e6) == "1 person shares it with you, 1.3 MB a second; the film takes 1.5");
    s.silent_ms = 12345;
    CHECK(status_text(s) == "Nothing has arrived for 12 seconds. It goes on when the network is back.");
    s.silent_ms = 0;
    std::string text(1000, 'x');
    for (size_t i = 0; i < text.size(); ++i) text[i] = static_cast<char>(i * 7);
    for (const size_t size : {0, 1, 55, 56, 63, 64, 65, 119, 120, 128, 700, 1000}) {
        Sha1 sum;
        size_t at = 0;
        for (; at + 128 < size; at += 128) sum.add(text.data() + at, 128);
        sum.add(text.data() + at, size - at);
        CHECK(sum.result() == sha1(text.data(), size));
    }
    CHECK(!parse_answer("d14:failure reason2:noe", peers, interval) && !parse_answer("<html>", peers, interval));
}

// Against people who share it from this computer: good, slow, lying and leaving ones.
void test_torrent() {
    using namespace torrent;
    constexpr uint32_t kPiece = 64 * 1024;
    const auto film = std::make_shared<Bytes>(3 * 1024 * 1024 + 777);
    const std::string info = describe_file(*film, "film.mkv", kPiece);
    Source source;
    source.hash = sha1(info.data(), info.size());
    Options options;
    options.allow_local = true;
    options.memory = 16 * kPiece;
    options.give_up_ms = 1500;
    std::vector<uint8_t> out(300 * 1000);
    const auto right = [&](player::ByteSource& f, uint64_t at) {
        const auto n = static_cast<uint32_t>(std::min<uint64_t>(out.size(), film->size() - at));
        return f.read(at, out.data(), n) == static_cast<int32_t>(n) && std::memcmp(out.data(), &film->data[at], n) == 0;
    };
    {
        using Manners = PretendSeeder::Manners;
        std::vector<std::unique_ptr<PretendSeeder>> sharing;
        std::vector<uint16_t> ports{1, 9};  // nobody is there
        for (const Manners& m : {Manners{400000, 0, 0}, Manners{0, 0, 0}, Manners{0, 5, 0}, Manners{0, 0, 10}, Manners{20000, 0, 0}}) {
            sharing.push_back(std::make_unique<PretendSeeder>(film, info, kPiece, m));
            CHECK(sharing.back()->start());
            ports.push_back(sharing.back()->port());
        }
        PretendTracker tracker(ports);
        CHECK(tracker.start());
        source.trackers = {"dht:something", "tracker:" + tracker.address(), "udp://127.0.0.1:1/announce", "nonsense"};
        Torrent t(options);
        CHECK(t.start(source));
        TorrentIo io(t);
        const auto f = io.open("");
        CHECK(f && f->size() == film->size() && t.file_name() == "film.mkv");
        for (uint64_t at = 0; at < film->size(); at += out.size()) CHECK(right(*f, at));
        std::mt19937 rng(5);
        for (int i = 0; i < 20; ++i) CHECK(right(*f, rng() % film->size()));
        const auto s = t.stats();
        CHECK(s.trackers == 2 && s.answered == 1 && s.pieces.held <= 16 && s.received > film->size());
        // All leave while somebody reads: stop() ends the waiting.
        sharing.clear();
        platform::Thread reader;
        std::atomic<bool> done{false};
        CHECK(reader.start("reader", 65536, [&] {
            for (uint64_t at = 0; f->read(at % film->size(), out.data(), 1000) > 0;) at += 200000;
            done = true;
        }));
        platform::sleep_us(200 * 1000);
        const uint64_t from = platform::now_us();
        t.stop();
        reader.join();
        CHECK(done && platform::now_us() - from < 2000 * 1000);
        CHECK(f->read(0, out.data(), 1) == -1);  // still safe to hold
    }
    {
        // Among many it is luck whether the liar gives anything. Here it is alone at first.
        PretendSeeder liar(film, info, kPiece, {0, 5, 0}), good(film, info, kPiece, {0, 0, 0});
        CHECK(liar.start() && good.start());
        source.trackers = {};
        Options patient = options;
        patient.give_up_ms = 20000;
        Torrent t(patient);
        CHECK(t.start(source));
        t.add_peers({{server::kLoopback, liar.port()}});
        const auto f = TorrentIo(t).open("");
        CHECK(f);
        platform::Thread reader;
        std::atomic<bool> whole{true};
        CHECK(reader.start("reader", 65536, [&] {
            for (uint64_t at = 0; at < film->size(); at += out.size()) whole = whole && right(*f, at);
        }));
        for (int i = 0; i < 1000 && t.stats().spoiled == 0; ++i) platform::sleep_us(10 * 1000);
        CHECK(t.stats().spoiled > 0);
        t.add_peers({{server::kLoopback, good.port()}});
        reader.join();
        CHECK(whole);
        // Whoever was caught is not asked again.
        const uint32_t caught = liar.blocks();
        for (uint64_t at = 0; at < film->size(); at += out.size()) CHECK(right(*f, at));
        CHECK(liar.blocks() == caught);
    }
    {
        // Far away and slow. A jump comes while all of them are busy with what follows the
        // old place: the new piece goes first. One piece takes 0.2 s on this line.
        std::vector<std::unique_ptr<PretendSeeder>> sharing;
        std::vector<Address> peers;
        for (int i = 0; i < 5; ++i) {
            sharing.push_back(std::make_unique<PretendSeeder>(film, info, kPiece, PretendSeeder::Manners{40000u + 20000u * i, 0, 0, 80}));
            CHECK(sharing.back()->start());
            peers.push_back({server::kLoopback, sharing.back()->port()});
        }
        source.trackers = {};
        Torrent t(options);
        CHECK(t.start(source));
        t.add_peers(peers);
        const auto f = TorrentIo(t).open("");
        CHECK(f && right(*f, 0));
        uint8_t byte = 0;
        for (const uint64_t at : {2500000u, 900000u, 1700000u}) {
            platform::sleep_us(300 * 1000);
            const uint64_t from = platform::now_us();
            CHECK(f->read(at, &byte, 1) == 1 && byte == film->data[at]);
            CHECK(platform::now_us() - from < 1500 * 1000);
        }
    }
    {
        // It says why it does not work.
        source.trackers = {};
        Torrent t(options);
        CHECK(t.start(source) && TorrentIo(t).open("") == nullptr && t.state() == State::Failed && t.error().find("Nobody") == 0);
        // The same object once more, given up by the user this time.
        CHECK(t.start(source));
        TorrentIo io(t);
        platform::Thread user;
        CHECK(user.start("user", 65536, [&] { platform::sleep_us(100 * 1000); io.cancel(); }));
        CHECK(io.open("") == nullptr && t.state() == State::Searching);
        options.memory = 3 * kPiece;
        PretendSeeder one(film, info, kPiece, {});
        CHECK(one.start());
        // The second time it is known what is in it and who has it: no tracker, no address.
        Hash back;
        CHECK(parse_hash(text_of(source.hash), back) && back == source.hash);
        Memory memory;
        CHECK(memory.find(source.hash).description.empty() && memory.find(source.hash).peers.empty());
        Options again = options;
        again.memory = 16 * kPiece;
        again.give_up_ms = 20000;
        again.starts = &memory;
        Source alone = source;
        alone.trackers = {};
        for (const bool first : {true, false}) {
            Torrent t(again);
            CHECK(t.start(alone));
            CHECK(first == (t.state() == State::Searching));
            if (first) t.add_peers({{server::kLoopback, one.port()}});
            const auto f = TorrentIo(t).open("");
            CHECK(f && right(*f, 0) && right(*f, film->size() - 1000));
            const auto s = t.stats();
            CHECK(s.described_ms > 0 && s.found_ms > 0 && s.reached_ms > 0 && s.block_ms >= s.reached_ms && s.piece_ms >= s.block_ms);
            t.stop();
            CHECK(memory.find(source.hash).description == info && memory.find(source.hash).peers.size() == 1 && memory.find(source.hash).peers[0].port == one.port());
        }
        {   // A wrong description, from a broken disk perhaps, is found out and asked for again.
            Memory broken;
            std::string other = info;
            other[other.size() / 2] = static_cast<char>(~other[other.size() / 2]);
            broken.keep(source.hash, {other, {{server::kLoopback, one.port()}}});
            Options careful = again;
            careful.starts = &broken;
            Torrent t(careful);
            CHECK(t.start(alone) && t.state() == State::Searching);
            const auto f = TorrentIo(t).open("");
            CHECK(f && right(*f, 0));
            t.stop();
            CHECK(broken.find(source.hash).description == info);
        }
        for (int i = 0; i < 20; ++i) memory.keep({static_cast<uint8_t>(i), 1}, {"x", {}});
        CHECK(memory.find(source.hash).description.empty() && memory.find({19, 1}).description == "x" && memory.find({12, 1}).description == "x" && memory.find({11, 1}).description.empty());
        Torrent small(options);
        CHECK(small.start(source));
        small.add_peers({{server::kLoopback, one.port()}});
        CHECK(TorrentIo(small).open("") == nullptr && small.error().find("too large") != std::string::npos);
        // Addresses of the own network are not taken from strangers.
        options.allow_local = false;
        Torrent closed(options);
        CHECK(closed.start(source));
        closed.add_peers({{server::kLoopback, one.port()}, {0xC0A80101, 80}, {0x0A000001, 80}, {0xAC100001, 80}, {0xE0000001, 80}, {0, 80}});
        platform::sleep_us(250 * 1000);
        CHECK(closed.stats().known == 0);
    }
}

void test_server() {
    using namespace stremio;
    CHECK(stats_address("http://192.168.1.5:11470/ab12/-1?tr=x%2Fy") == "http://192.168.1.5:11470/ab12/stats.json");
    ServerStats stats;
    CHECK(parse(R"({"peers":12,"downloadSpeed":1530000.5})", stats) && stats.peers == 12);
    CHECK(stats_text(stats) == "Your streaming server gets it from 12 computers, 1.5 MB a second");
    CHECK(parse(R"({"peers":-1,"downloadSpeed":"x"})", stats) && stats.peers == 0 && !parse("null", stats) && !parse("[", stats));
    Server server;
    CHECK(parse(R"({"address":"http://10.0.0.1:11470/","state":"ready","version":"4.20.12","error":""})", server) && server.state == Server::State::Ready);
    CHECK(stated_sharing("\U0001F464 726 \U0001F4BE 838 MB") == 726 && stated_sharing("\U0001F465: 3") == 3 && stated_sharing("726") == -1 && stated_sharing("\U0001F464 x") == -1);
    std::vector<Stream> streams(3);
    for (auto& s : streams) s.url = "http://10.0.0.1:11470/", s.server = true, s.height = 1080;
    streams[0].size = 900, streams[0].sharing = 1;  // the largest, but it would stop
    streams[1].size = 100, streams[1].sharing = 50;
    streams[2].size = 200;
    order_streams(streams, StreamOrder::Best);
    CHECK(streams[0].size == 200 && streams[1].size == 100 && streams[2].size == 900);
}

void test_subtitle_files() {
    using namespace player;
    const std::string marhaba = "\u0645\u0631\u062D\u0628\u0627 \u0628\u0643 \u0641\u064A \u0627\u0644\u0641\u064A\u0644\u0645 \u0627\u0644\u062C\u062F\u064A\u062F";
    const std::string ass = "\uFEFF[Script Info]\r\nPlayResY: 720\r\n[V4+ Styles]\r\nFormat: Name, Fontname, Alignment\r\nStyle: Default,A Font With A Long English Name,2\r\nStyle: Sign,Arial,8\r\n"
        "[Events]\r\nFormat: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\r\n"
        "Dialogue: 0,0:01:05.50,0:01:07.00,Sign,,0,0,0,,{\\blur3\\c&HFFFFFF&}up\\Nhere, now\r\n"
        "Comment: 0,0:00:01.00,0:00:02.00,Default,,0,0,0,,no\r\n"
        "Dialogue: 0,0:00:01.00,0:00:02.25,Default,,0,0,0,,{\\fad(100,100)}" + marhaba + "\r\n"
        "Dialogue: 0,0:00:03.00,0:00:02.00,Default,,0,0,0,,backwards\r\nDialogue: broken\r\nDialogue: 0,x,y,z";
    auto cues = parse_subtitles(ass);
    CHECK(cues.size() == 2 && cues[0].start_us == 1000000 && cues[0].end_us == 2250000 && cues[0].text == marhaba && !cues[0].top);
    CHECK(cues.size() == 2 && cues[1].text == "up\nhere, now" && cues[1].top && cues[1].start_us == 65500000);
    CHECK(looks_arabic(ass) && !looks_arabic("[Events]\nDialogue: 0,0:00:01.00,0:00:02.00,D,,0,0,0,,Only English in here, as long as you like"));
    // As Windows writes them, in both orders.
    for (const bool big : {false, true}) {
        std::string wide = big ? "\xFE\xFF" : "\xFF\xFE";
        const std::string srt = "1\r\n00:00:01,000 --> 00:00:02,000\r\n" + marhaba + "\U0001F600\r\n";
        for (size_t i = 0; i < srt.size();) {
            const uint32_t c = ui::next_codepoint(srt, i);
            for (const uint32_t u : c < 0x10000 ? std::vector<uint32_t>{c} : std::vector<uint32_t>{0xD800 + ((c - 0x10000) >> 10), 0xDC00 + (c & 0x3FF)}) {
                wide += static_cast<char>(big ? u >> 8 : u);
                wide += static_cast<char>(big ? u : u >> 8);
            }
        }
        cues = parse_subtitles(wide);
        CHECK(cues.size() == 1 && cues[0].text == marhaba + "\U0001F600" && looks_arabic(wide));
        for (size_t cut = 0; cut < 80; ++cut) parse_subtitles(wide.substr(0, cut));
    }
    for (size_t cut = 0; cut < ass.size(); ++cut) parse_subtitles(ass.substr(0, cut));
}

// The ways in which releases are named.
void test_names() {
    using namespace stremio;
    bool ten = false;
    for (const char* name : {"Film.2020.1080p.BluRay.x264.10bit-GRP", "Show.S01E02.Hi10P.x264", "Film x264 10-bit", "Film.DDP5.1.10bit.H.264"})
        CHECK(stated_format(name, &ten) == "H.264" && ten);
    for (const char* name : {"Film.2020.720p.10bit.BluRay.HEVC.x265-GRP", "FHD 1080 x265 10 bit", "Film.DTS5.1.x265.10bit"}) CHECK(stated_format(name, &ten) == "HEVC" && ten);
    CHECK(stated_format("Film.2020.1080p.WEB-DL.DDP5.1.H.264-GRP", &ten) == "H.264" && !ten);
    for (const char* name : {"Film.2024.CAM.1080p", "Film 1080p HD-TS x264", "Film.2024.1080p.HDTC", "Film.1080p.TS.x264", "Film.TELESYNC"}) CHECK(stated_flaw(name) == "filmed in a cinema");
    for (const char* name : {"Film.2010.3D.1080p.HSBS.x264", "Film 1080p Half-SBS 3D", "Film.3D.BluRay"}) CHECK(stated_flaw(name).find("3D") == 0);
    for (const char* name : {"Film.1080p.DV.HEVC", "Film.Dolby.Vision.H265", "Film.HDRip.DV.x265"}) CHECK(stated_flaw(name).find("Dolby") == 0);
    for (const char* name : {"Film.1080p.DV.HDR10.HEVC", "Film 1080p.ts", "Film.2020.1080p.DTS.x264", "Step Up 3D (2010) 720p", "Film.HDR.2160p", "Camera 1080p", "Film.DVDRip"}) CHECK(stated_flaw(name).empty());
    CHECK(stated_height("Film 1920x800 x264") == 1080 && stated_height("1280x536") == 720 && stated_height("3840x1600") == 2160 && stated_height("1920x") == 0 && stated_height("1920x800abc") == 0);
}

void test_films() {
    using app::comes_before;
    CHECK(comes_before("Show 2.mkv", "Show 10.mkv") && !comes_before("Show 10.mkv", "Show 2.mkv") && comes_before("a", "B") && comes_before("Show 02", "show 3"));
    CHECK(!comes_before("x", "x") && comes_before("1x09", "1x10") && comes_before("a", "ab") && (comes_before("a01", "a1") != comes_before("a1", "a01")));
    CHECK(player::looks_arabic("\u0645\u0631\u062D\u0628\u0627 \u0628\u0643 \u0641\u064A \u0647\u0630\u0627 \u0627\u0644\u0641\u064A\u0644\u0645 \u0627\u0644\u062C\u062F\u064A\u062F"));
    CHECK(player::looks_arabic("1\n00:01 --> 00:02\n" + std::string(30, '\xC7') + " <i>x</i>") && !player::looks_arabic("d\xE9j\xE0 vu, une phrase assez longue pour le dire") && !player::looks_arabic(""));

    const std::string root = "test-films";
    std::filesystem::remove_all(root);
    std::filesystem::remove_all(root + "-moved");  // of a run that failed
    const auto put = [&](const std::string& name, const std::string& data) { CHECK(platform::write_file(root + "/" + name, data)); };
    CHECK(platform::make_folder(root) && platform::make_folder(root + "/Series") && platform::make_folder(root + "/Series/.hidden"));
    put("Film.mkv", std::string(100, 'x'));
    put("Film.srt", std::string(30, '\xC7'));
    put("Film.en.srt", "hello");
    put("Film 2.srt", "other film");
    put("notes.txt", "x");
    put("._Film.mkv", "x");
    put("Series/E10.MP4", "x");
    put("Series/E2.mp4", "x");
    std::vector<std::string> told;
    const std::vector<app::Films::Root> roots{{"no-such-folder", "USB disk 1"}, {root, "USB disk 2"}, {root + "/Series/.hidden", "USB disk 3"}};
    const auto log = [&](const std::string& line) { told.push_back(line); };
    const auto look = [](app::Films& films, const std::string& words) {
        films.search(words);
        for (int i = 0; i < 2000 && films.searching(); ++i) {
            films.update();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        CHECK(!films.searching() && !films.at_roots() && !films.in_folder());
        return films.lines().size();
    };
    {
        app::Films films(roots, "test-films.json", log);
        films.refresh();
        films.refresh();
        CHECK(told.size() == 1 && films.lines().size() == 2 && films.lines()[0].name == "USB disk 2" && films.lines()[1].search && films.where().empty() && !films.leave());
        films.enter(films.lines()[0]);
        CHECK(films.lines().size() == 2 && films.lines()[0].folder && films.lines()[1].name == "Film.mkv" && films.lines()[1].size == 100);
        CHECK(told.size() == 2 && told[1] == "films: a folder with 7 entries: 1 folders, 1 films, 0 of them cannot be read, 3 subtitle files");
        const auto s = films.stream(films.lines()[1]);
        CHECK(s.local && s.url == root + "/Film.mkv" && s.subtitles.size() == 2);
        CHECK(s.subtitles[0].language == "en" && s.subtitles[1].language == "ar" && s.subtitles[1].url == root + "/Film.srt");
        films.enter(films.lines()[0]);
        CHECK(films.where() == "USB disk 2 / Series" && films.lines().size() == 2 && films.lines()[0].name == "E2.mp4");
        CHECK(films.leave() && films.focus() == 0);
        films.at(root + "/Film.mkv", 600000, 1000000, true);
        films.at("elsewhere", 600000, 1000000, true);
        films.at(root + "/Film.mkv", 660000, 1000000, false);  // written beside the pictures
        films.at(root + "/Film.mkv", 600000, 1000000, false);
        CHECK(films.lines()[1].left_ms == 600000);
        // The search: words in any order, also of the folder, nothing hidden.
        CHECK(look(films, "") == 3 && films.lines()[0].name == "E2.mp4" && films.lines()[1].name == "E10.MP4" && films.where() == "All films");
        CHECK(films.lines()[0].note == "USB disk 2 / Series" && films.lines()[2].note == "USB disk 2" && films.lines()[2].left_ms == 600000);
        CHECK(look(films, " mkv  FILM ") == 1 && films.lines()[0].name == "Film.mkv");
        CHECK(films.stream(films.lines()[0]).subtitles.size() == 2);
        CHECK(look(films, "series") == 2 && look(films, "nothing") == 0 && look(films, "test-films") == 0);
        CHECK(films.leave() && films.at_roots() && films.lines()[static_cast<size_t>(films.focus())].search);
        films.search("x");  // left before it ends
        CHECK(films.leave() && !films.searching() && !films.update());
        CHECK(films.show(root + "/Series/E2.mp4") && films.focus() == 0 && films.where() == "USB disk 2 / Series" && films.leave() && films.leave() && films.at_roots());
        CHECK(!films.show("elsewhere/E2.mp4") && !films.show(root + "/Series/gone.mkv"));
    }
    {
        app::Films films(roots, "test-films.json");
        films.refresh();
        // What was left stands above the disks.
        CHECK(films.lines().size() == 3 && films.lines()[0].name == "Film.mkv" && films.lines()[0].note == "USB disk 2" && films.lines()[0].left_ms == 600000 && !films.lines()[0].folder);
        CHECK(films.stream(films.lines()[0]).subtitles.size() == 2);
        films.at(root + "/Film.mkv", 700000, 1000000, true);
        CHECK(films.show(root + "/Film.mkv") && films.focus() == 1);
        CHECK(films.lines()[1].left_ms == 700000 && films.lines()[1].length_ms == 1000000);
        films.at(root + "/Film.mkv", 990000, 1000000, true);
        CHECK(films.lines()[1].left_ms == 0 && films.lines()[1].seen);
        films.at(root + "/Film.mkv", 5000, 1000000, true);  // only looked into again
        CHECK(films.lines()[1].seen && films.leave() && films.lines().size() == 2);
        // The same name and the same size in another folder, or the same disk in another place.
        CHECK(platform::make_folder(root + "/Other"));
        put("Other/E2.mp4", "x");
        put("Series/Film.mkv", std::string(100, 'x'));
        const auto line = [](app::Films& of, const std::string& film) {
            CHECK(of.show(film));
            return of.lines()[static_cast<size_t>(of.focus())];
        };
        CHECK(line(films, root + "/Series/E2.mp4").left_ms == 0);
        films.at(root + "/Series/E2.mp4", 500000, 1000000, true);
        CHECK(line(films, root + "/Series/E2.mp4").left_ms == 500000 && line(films, root + "/Other/E2.mp4").left_ms == 0);
        CHECK(!line(films, root + "/Series/Film.mkv").seen && line(films, root + "/Film.mkv").seen);
        std::filesystem::rename(root, root + "-moved");
        app::Films moved({{root + "-moved", "USB disk 1"}}, "test-films.json");
        moved.refresh();
        CHECK(moved.lines()[0].note == "USB disk 1 / Series");
        CHECK(line(moved, root + "-moved/Series/E2.mp4").left_ms == 500000 && line(moved, root + "-moved/Other/E2.mp4").left_ms == 0);
        std::filesystem::rename(root + "-moved", root);
        platform::write_file("test-films.json", "[1,{\"film\":3},{\"film\":\"a\",\"ms\":-1,\"length_ms\":2},{\"film\":\"none\",\"ms\":1,\"length_ms\":2},{\"film\":\"/9\",\"ms\":1,\"length_ms\":2}]");
        app::Films odd(roots, "test-films.json");
        odd.refresh();
        CHECK(odd.lines().size() == 2);
        CHECK(films.show(root + "/Film.mkv"));
        std::filesystem::remove_all(root);
        films.refresh();
        CHECK(!films.trouble().empty() && films.lines().empty() && films.at_roots());
        CHECK(look(films, "") == 0);
    }
    platform::remove_file("test-films.json");
}

void test_experience() {
    const char* const file = "test-played.json";
    platform::remove_file(file);
    stremio::Stream good, bad;
    good.addon = "A", good.torrent = true;
    bad.addon = "B";
    app::Outcome smooth, rough, failed;
    smooth.started = true, smooth.watched_s = 1200, smooth.mbit_a_second = 14.5, smooth.shown = 28800, smooth.stalls = 1;
    rough.started = true, rough.watched_s = 300, rough.mbit_a_second = 20, rough.shown = 7000, rough.stalls = 6;
    failed.gave_up = true;
    {
        app::Experience e(file);
        CHECK(e.lessons().smooth == 0 && e.lessons().rough == 0 && e.lessons().poor.empty());
        e.add(good, app::Outcome{});  // the user went back
        {
            // Something else than the film: no praise, and three times is a bad source.
            app::Experience other("");
            app::Outcome wrong = smooth;
            wrong.wrong = true;
            for (int i = 0; i < 3; ++i) {
                CHECK(other.lessons().poor.empty());
                other.add(bad, wrong);
            }
            CHECK(other.lessons().poor.size() == 1 && other.lessons().smooth == 0);
        }
        e.add(good, smooth);
        e.add(good, rough);
        CHECK(e.lessons().smooth == 14.5 && e.lessons().rough == 0);  // one is not enough
        rough.mbit_a_second = 18;
        e.add(good, rough);
        CHECK(e.lessons().rough == 18);
        app::Outcome glance = smooth;
        glance.watched_s = 20, glance.mbit_a_second = 50;
        e.add(good, glance);  // says nothing about the line
        rough.mbit_a_second = 5;  // less than what played well: the fault of that source
        e.add(good, rough), e.add(good, rough);
        CHECK(e.lessons().smooth == 14.5 && e.lessons().rough == 18);
        stremio::Stream local;
        local.local = true;
        for (int i = 0; i < 5; ++i) e.add(local, failed);
        e.add(bad, failed), e.add(bad, failed);
        CHECK(e.lessons().poor.empty());
        e.add(bad, failed);
        CHECK(e.lessons().poor == std::vector<std::string>{"B / link"});
    }
    {
        app::Experience e(file);
        CHECK(e.lessons().smooth == 14.5 && e.lessons().poor.size() == 1);
        for (int i = 0; i < 3; ++i) e.add(bad, smooth);
        CHECK(e.lessons().poor.empty());  // as many worked
        app::Outcome light = smooth;
        light.mbit_a_second = 3;
        for (int i = 0; i < 200; ++i) e.add(good, light);
        CHECK(e.lessons().smooth == 3 && e.lessons().rough == 0);  // old ones are forgotten
    }
    platform::write_file(file, "[3,{\"source\":1},{\"source\":\"x\",\"started\":true,\"kbit\":-5,\"smooth\":true}]");
    CHECK(app::Experience(file).lessons().smooth == 0);
    platform::remove_file(file);

    // What it changes.
    std::vector<stremio::Stream> all(3);
    for (size_t i = 0; i < 3; ++i) all[i].url = "u" + std::to_string(i), all[i].addon = "A", all[i].height = 1080;
    all[0].size = 6750000000, all[1].size = 9000000000, all[2].size = 3000000000;  // 10, 13.3 and 4.4 Mbit/s in 90 minutes
    all[0].height = all[1].height = 1080, all[2].height = 720;
    CHECK(stremio::suggested(all, 90, 100e6) == 0 && stremio::suggested(all, 90, 0) == 2);
    CHECK(stremio::suggested({all[1], all[2]}, 90, 100e6) == 1 && stremio::suggested({all[1], all[2]}, 90, 100e6, {}, {14, 0, {}}) == 0);
    CHECK(stremio::suggested(all, 90, 100e6, {}, {0, 10, {}}) == 2 && stremio::suggested(all, 90, 0, {}, {11, 0, {}}) == 0);
    all[0].addon = "B";
    all[2].size = 6000000000, all[2].height = 1080;
    CHECK(stremio::suggested(all, 90, 100e6) == 2);
    CHECK(stremio::suggested(all, 90, 100e6, {}, {0, 0, {"A / link"}}) == 0);
    all[0].last = true;
    CHECK(stremio::suggested(all, 90, 100e6, {}, {0, 0, {"B / link"}}) == 0);
}

void test_start_guard() {
    const std::string file = "test-starting";
    platform::remove_file(file);
    for (const int before : {0, 1, 2, 3, 1, 2, 3}) {
        const app::StartGuard guard(file);
        CHECK(guard.before() == before && guard.careful() == (before == 3));
    }
    {
        app::StartGuard guard(file);
        guard.update(19 * 1000 * 1000);
        CHECK(app::StartGuard(file).before() == 2);
        guard.update(21 * 1000 * 1000);
    }
    CHECK(app::StartGuard(file).before() == 0);
    platform::write_file(file, "rubbish");
    CHECK(app::StartGuard(file).before() == 0 && app::StartGuard("").before() == 0);
    platform::remove_file(file);
    const std::string folder = "test-kept";
    std::filesystem::remove_all(folder);
    CHECK(app::empty_folder(folder) == 0 && app::empty_folder("") == 0);
    CHECK(platform::make_folder(folder) && platform::make_folder(folder + "/in") && platform::write_file(folder + "/1", "x") && platform::write_file(folder + "/2", "x") && platform::write_file(folder + "/in/3", "x"));
    CHECK(app::empty_folder(folder) == 2 && platform::file_size(folder + "/in/3") == 1 && platform::file_size(folder + "/1") == 0);
    std::filesystem::remove_all(folder);
}

void test_streams() {
    using stremio::stated_height;
    using stremio::stated_size;
    CHECK(stated_height("Film.2160.2020.1080p.WEB") == 1080 && stated_height("4K HDR") == 2160 && stated_height("UHD BluRay 1080p") == 1080);
    CHECK(stated_height("Add-on\n720P") == 720 && stated_height("[1080i]") == 1080 && stated_height("1080") == 0 && stated_height("Seven 21080p") == 0);
    CHECK(stated_height("") == 0 && stated_height("Watch now, HD") == 0 && stated_height("1920x1080") == 1080);
    CHECK(stated_size("\xF0\x9F\x92\xBE 2.5 GB") == 2500000000 && stated_size("1,4GiB x") == 1400000000 && stated_size("(700MB)") == 700000000);
    CHECK(stated_size("5.1 audio, 12 seeds") == 0 && stated_size("20 MB/s") == 0 && stated_size("GB") == 0 && stated_size("0 GB") == 0);
    CHECK(stated_size("99999999999999999999999 GB") == 0 && stated_size("50 MB/s, 3 GB") == 3000000000);

    using stremio::stated_wrong_codec;
    CHECK(stated_wrong_codec("Film.2020.1080p.AV1.Opus.mkv") == "AV1" && stated_wrong_codec("[av1]") == "AV1" && stated_wrong_codec("a\nVP9") == "VP9");
    CHECK(stated_wrong_codec("HEVC x265").empty() && stated_wrong_codec("WMAV1 AV10 CAV1").empty() && stated_wrong_codec("av").empty());
    std::vector<stremio::Stream> two(2);
    two[0].url = two[1].url = "https://a/", two[0].height = two[1].height = 1080, two[0].size = 9, two[1].size = 5, two[0].codec = "AV1";
    stremio::order_streams(two, stremio::StreamOrder::Best);
    CHECK(two[0].codec.empty());

    // The source to begin with.
    using stremio::stated_format;
    using stremio::stated_minutes;
    bool ten = false;
    CHECK(stated_format("Film.1080p.HEVC.10bit-X", &ten) == "HEVC" && ten && stated_format("x265", &ten) == "HEVC" && !ten);
    CHECK(stated_format("WEB H.264 AAC") == "H.264" && stated_format("AVC") == "H.264" && stated_format("[Hi10P]", &ten) == "H.264" && ten);
    CHECK(stated_format("H.265 10-bit", &ten) == "HEVC" && ten && stated_format("1080p").empty() && stated_format("").empty());
    CHECK(stated_minutes("24 min") == 24 && stated_minutes("1h 32min") == 92 && stated_minutes("2h") == 120 && stated_minutes("45") == 45);
    CHECK(stated_minutes("") == 0 && stated_minutes("long") == 0 && stated_minutes("99999999999 min") == 0);
    {
        std::vector<stremio::Stream> all;
        const auto add = [&](int height, uint64_t mb, int sharing) -> stremio::Stream& {
            stremio::Stream s;
            s.url = "torrent:" + std::to_string(all.size()), s.torrent = true, s.height = height, s.size = mb * 1000000, s.sharing = sharing;
            all.push_back(s);
            return all.back();
        };
        CHECK(stremio::suggested(all, 24, 0) == -1);
        add(2160, 900, 900);                  // 0: too large
        add(1080, 700, 900).codec = "AV1";    // 1
        add(1080, 700, 3);                    // 2: hardly anybody
        add(1080, 700, 900).flaw = "filmed";  // 3
        add(0, 700, 900);                     // 4: unknown picture
        CHECK(stremio::suggested(all, 24, 0) == -1);
        add(720, 300, 500);                   // 5
        add(1080, 1900, 400);                 // 6: 10.6 Mbit/s
        CHECK(stremio::suggested(all, 24, 0) == 5 && stremio::suggested(all, 24, 4e6) == 6 && stremio::suggested(all, 24, 1e6) == 5);
        add(1080, 700, 40);                   // 7: 3.9 Mbit/s
        add(1080, 750, 120);                  // 8
        CHECK(stremio::suggested(all, 24, 0) == 8 && stremio::suggested(all, 24, 0, {"torrent:8"}) == 7 && stremio::suggested(all, 24, 0, {"torrent:8", "torrent:7"}) == 5);
        CHECK(stremio::suggested(all, 24, 100e6, {"torrent:8", "torrent:7", "torrent:6"}) == 5);
        add(1080, 0, -1).torrent = false;     // 9: a direct one, of unknown size
        CHECK(stremio::suggested(all, 24, 0) == 8 && stremio::suggested(all, 0, 0) == 9);
        add(1080, 5400, 800);                 // 10: 30 Mbit/s, on any line
        CHECK(stremio::suggested(all, 24, 100e6, {"torrent:8", "torrent:7", "torrent:6", "torrent:9"}) == 5);
        all[10].size = 40000000000;           // a whole season
        CHECK(stremio::needed_rate(all[10], 24) == 0 && std::fabs(stremio::needed_rate(all[7], 24) - 3.89) < 0.01);
        all[7].last = true;
        CHECK(stremio::suggested(all, 24, 0) == 7);
        all[7].codec = "AV1";
        CHECK(stremio::suggested(all, 24, 0) == 8);
    }
    {
        stremio::Details d;
        CHECK(stremio::parse(R"({"streams":[{"name":"1080p x264 10bit","url":"a"},{"name":"HDCAM 1080p","url":"b"},{"name":"720p HEVC 10bit","url":"c"}]})", d));
        CHECK(d.streams[0].codec == "H.264 10-bit" && !d.streams[1].flaw.empty() && d.streams[2].codec.empty() && d.streams[2].format == "HEVC" && d.streams[2].flaw.empty());
    }
    {   // The quality that is preferred. Another one takes its place when there is no better way.
        using stremio::away_from;
        CHECK(away_from(0, 480) == 0 && away_from(1080, 1080) == 0 && away_from(480, 576) == 0 && away_from(720, 720) == 0);
        CHECK(away_from(1080, 720) < away_from(1080, 480) && away_from(1080, 480) < away_from(1080, 240));
        CHECK(away_from(720, 480) < away_from(720, 1080) && away_from(720, 1080) < away_from(720, 360));
        CHECK(away_from(480, 720) < away_from(480, 1080));
        std::vector<stremio::Stream> all;
        const auto add = [&](int height, uint64_t mb, const char* addon = "A") {
            stremio::Stream s;
            s.url = std::to_string(all.size()), s.height = height, s.size = mb * 1000000, s.addon = addon;
            all.push_back(s);
        };
        const auto first = [&](int wish, std::vector<std::string> tried = {}, const stremio::Lessons& lessons = {}) { return stremio::suggested(all, 90, 0, tried, lessons, wish); };
        add(1080, 4000), add(720, 2000), add(480, 700), add(360, 300);  // 5.9, 3, 1 and 0.4 Mbit/s
        CHECK(first(0) == 0 && first(1080) == 0 && first(720) == 1 && first(480) == 2);
        CHECK(first(1080, {"0"}) == 1 && first(720, {"1"}) == 2 && first(720, {"1", "2"}) == 0 && first(480, {"2"}) == 1 && first(480, {"0", "1", "2"}) == 3);
        // Too heavy: the next smaller one. Of unknown size: it may well do.
        all[0].size = 9000000000;
        CHECK(first(1080) == 1);
        all[0].size = 0;
        CHECK(first(1080) == 0 && first(0) == 1);
        // Not from where most did not start, and never what cannot be played.
        all[0].addon = "B";
        CHECK(first(1080, {}, {0, 0, {"B / link"}}) == 1);
        all[1].codec = "AV1";
        CHECK(first(720) == 2);
        all[3].last = true;
        CHECK(first(1080) == 3);  // it goes on with the one of last time
    }
    CHECK(app::line_after(0, 4.1e6) == 4100 && app::line_after(4000, 1e6) == 3200 && app::line_after(4000, 0) == 3200 && app::line_after(0, 1e30) == 1000000);

    const auto stream = [](const char* name, int height, uint64_t size, bool playable = true) {
        stremio::Stream s;
        s.name = name, s.height = height, s.size = size, s.url = playable ? "https://a/" : "";
        return s;
    };
    const std::vector<stremio::Stream> listed{stream("a", 0, 0), stream("b", 2160, 9000), stream("no", 1080, 1, false), stream("c", 720, 700),
                                              stream("d", 1080, 0), stream("e", 1080, 2000), stream("f", 1080, 5000), stream("g", 0, 0)};
    const auto names = [&](stremio::StreamOrder order, int wish = 0) {
        auto all = listed;
        stremio::order_streams(all, order, wish);
        std::string text;
        for (const auto& s : all) text += s.name + ' ';
        return text;
    };
    CHECK(names(stremio::StreamOrder::Best) == "f e d c a g b no ");
    CHECK(names(stremio::StreamOrder::Best, 720) == "c f e d a g b no " && names(stremio::StreamOrder::Best, 1080) == "f e d c a g b no " && names(stremio::StreamOrder::Best, 480) == "c f e d a g b no ");
    CHECK(names(stremio::StreamOrder::AsListed, 720) == "a b c d e f g no ");
    CHECK(names(stremio::StreamOrder::Smallest) == "c e f a d g b no ");
    CHECK(names(stremio::StreamOrder::AsListed) == "a b c d e f g no ");
}

// The log must not carry keys: only the server of an address stays.
void test_log_text() {
    const auto clean = [](const char* line) { return app::without_addresses(line); };
    CHECK(clean("engine: opening https://cdn.example:8080/KEY/film.mkv?token=KEY") == "engine: opening https://cdn.example:8080/...");
    CHECK(clean("image: https://posters.example/KEY/a.jpg: HTTP 404") == "image: https://posters.example/... HTTP 404");
    CHECK(clean("a https://user:KEY@one.example/x and http://two.example?KEY.") == "a https://one.example/... and http://two.example/...");
    CHECK(clean("{\"url\":\"https://a.example/KEY\",\"b\":1}") == "{\"url\":\"https://a.example/...\",\"b\":1}");
    CHECK(clean("https://a.example/one,https://user@b.example/KEY 'x'") == "https://a.example/... 'x'");
    CHECK(clean("https://a.example?u=me@KEY") == "https://a.example/...");
    CHECK(clean("play: 'Film' from https://a.example, 2 files") == "play: 'Film' from https://a.example, 2 files");
    CHECK(clean("://") == "://" && clean("").empty() && clean("nothing / here") == "nothing / here");
    // The one place that writes the log uses it.
    std::string source;
    CHECK(platform::read_file(SOURCE_DIR "/src/app/log_ps4.cpp", source));
    CHECK(source.find("without_addresses(written)") != std::string::npos && source.find("fprintf(g_file, \"%8lu ms  %s\\n\", ms, line)") != std::string::npos);
}

// Several threads draw one picture in parts: together they must give the same.
void test_drawing_in_parts() {
    std::mt19937 rng(6);
    for (const bool deep : {false, true})
        for (const auto& [sw, sh] : {std::pair{640, 360}, {320, 181}, {64, 48}}) {
            const int pitch = (sw + 1) / 2 * 2 * (deep ? 2 : 1);
            std::vector<uint8_t> y(static_cast<size_t>(pitch) * sh), uv(static_cast<size_t>(pitch) * ((sh + 1) / 2));
            for (auto* plane : {&y, &uv})
                for (size_t i = 0; i < plane->size(); ++i) (*plane)[i] = deep && i % 2 ? rng() % 4 : rng();
            const player::Nv12Image image{y.data(), uv.data(), pitch, sw, sh, deep};
            const player::Rect r{3, 5, 640, 350};
            std::vector<uint32_t> whole(650 * 360), parts(650 * 360);
            player::draw_nv12(image, whole.data(), 650, r);
            for (int i = 0; i < 4; ++i) player::draw_nv12(image, parts.data(), 650, r, r.h * i / 4, r.h * (i + 1) / 4);
            CHECK(whole == parts);
        }
}

// Every first choice must have room for 1920x1088 pictures, or the console refuses it.
void test_decoder_limits() {
    using player::VideoCodec;
    const auto first = [](VideoCodec codec, uint32_t profile, uint32_t level) {
        const auto l = player::decoder_limits(codec, profile, level).at(0);
        return std::pair{l.profile, l.level};
    };
    // The open films: refused on the console as 77/30 and 77/31.
    for (const auto& [profile, level] : {std::pair{77, 30}, {77, 31}, {66, 30}, {100, 31}, {100, 40}, {66, 9}})
        CHECK(first(VideoCodec::H264, profile, level) == std::pair(100u, 40u));
    CHECK(first(VideoCodec::H264, 100, 51) == std::pair(100u, 51u));
    CHECK(player::decoder_limits(VideoCodec::H264, 100, 51).back().level == 40);
    CHECK(first(VideoCodec::Hevc, 1, 93) == std::pair(1u, 120u) && first(VideoCodec::Hevc, 2, 120) == std::pair(2u, 120u));
    CHECK(first(VideoCodec::Hevc, 2, 150) == std::pair(2u, 150u));
}

void test_subtitles() {
    using player::parse_subtitles;
    const auto srt = parse_subtitles("\xEF\xBB\xBF" "1\r\n00:00:01,500 --> 00:00:03,000 X1:1\r\n<i>One</i>\r\n{\\an8}two\r\n\r\n"
                                     "2\r\n01:00:00,000 --> 01:00:01,000\r\na < b & c\r\n");
    CHECK(srt.size() == 2 && srt[0].start_us == 1500000 && srt[0].end_us == 3000000 && srt[0].text == "One\ntwo");
    CHECK(srt[1].start_us == 3600000000LL && srt[1].text == "a < b & c");
    const auto vtt = parse_subtitles("WEBVTT\n\nNOTE nothing\n\nname\n00:02.250 --> 00:04.000 align:start\n<v Bob>Hi &amp; bye\n\n"
                                     "00:01.000 --> 00:02.500\nearlier\n");
    CHECK(vtt.size() == 2 && vtt[0].text == "earlier" && vtt[1].text == "Hi & bye");
    CHECK(player::text_at(vtt, 2300000) == "earlier\nHi & bye" && player::text_at(vtt, 2500000) == "Hi & bye");
    CHECK(player::text_at(vtt, 0).empty() && player::text_at(vtt, 4000000).empty());
    // Windows-1252, and entries that make no sense.
    CHECK(parse_subtitles("1\n00:00:01,000 --> 00:00:02,000\n\xE9t\xE9 \x9C\n")[0].text == "\u00e9t\u00e9 \u0153");
    CHECK(parse_subtitles("1\n00:00:03,000 --> 00:00:02,000\nx\n\n2\n --> \ny\n\n--> 00:00\n").empty());
    CHECK(parse_subtitles("").empty() && parse_subtitles("\n\n\r").empty());
    const auto ass_text = [](const std::string& event) {
        player::Cue cue;
        player::read_ass(event, {}, cue);
        return cue.text;
    };
    CHECK(ass_text("5,0,Default,,0,0,0,,{\\i1\\nx}Hello, you\\Nthere{\\i0}") == "Hello, you\nthere");
    CHECK(ass_text("5,0,Default").empty() && ass_text("5,0,D,,0,0,0,,{\\p1}m 0 0 l 1 1").empty());
    std::mt19937 rng(7);
    const std::string pieces = "0123:,.->\n\r <{\\}&;a\xC3\xA9";
    for (int round = 0; round < 3000; ++round) {
        std::string junk = "00:00:01,000 --> 00:00:02,000\n";
        for (unsigned n = rng() % 60; n > 0; --n) junk += pieces[rng() % pieces.size()];
        parse_subtitles(junk);
        ass_text(junk);
    }
}

void test_utf8() {
    for (const uint32_t c : {0x24u, 0xE9u, 0x20ACu, 0x1F600u}) {
        std::string s;
        ui::append_utf8(s, c);
        size_t at = 0;
        CHECK(ui::next_codepoint(s, at) == c && at == s.size());
    }
}

void test_http_errors() {
    using network::Cause;
    const auto cause = [](uint32_t error, uint32_t ssl = 0, uint32_t detail = 0) {
        return network::classify(static_cast<int>(error), static_cast<int>(ssl), detail);
    };
    CHECK(cause(0) == Cause::None);
    CHECK(cause(0x80436007) == Cause::Dns && cause(0x80436003) == Cause::Dns);
    CHECK(cause(0x80431063) == Cause::Connection && cause(0x80410124) == Cause::Connection);
    CHECK(cause(0x804101E6) == Cause::Dns && cause(0x804101E9) == Cause::Dns && cause(0x804101EB) == Cause::Connection);
    CHECK(network::plain_reason(403, Cause::None) == "The server refuses access" && network::plain_reason(200, Cause::None).empty());
    CHECK(!network::plain_reason(0, Cause::Dns).empty());
    CHECK(cause(0x80431068) == Cause::Timeout);
    CHECK(cause(0x80435060) == Cause::Certificate);
    CHECK(cause(0x80431075, 0x80435060) == Cause::Certificate);
    CHECK(cause(0x80431075, 0, 0x20) == Cause::Certificate);
    // A handshake failure alone must not count as a refused certificate.
    CHECK(cause(0x80435061) == Cause::Tls && cause(0x80431075, 0, 0x01) == Cause::Tls);
    // Recorded on a PS4 with self-signed, wrong host and expired certificates.
    CHECK(cause(0x8095F00C, 0x8095F00A, 0x20) == Cause::Certificate);
    CHECK(cause(0x8095F00B, 0x8095F00A, 0x04) == Cause::Certificate);
    CHECK(cause(0x8095F00D, 0x8095F00A, 0x08) == Cause::Certificate);
    CHECK(cause(0x8095F00A) == Cause::Tls);
    CHECK(cause(0x80431022) == Cause::Other);
    CHECK(network::certificate_detail(0x28) == "expired, unknown CA");
}

void test_run_check() {
    using player::Verdict;
    std::vector<std::string> problems;
    const auto good = [](int64_t offset_us = 10000, int64_t drift_us = 0) {
        player::Run r;
        r.finished = true;
        r.length_ms = 20000;
        r.first_frame_ms = 100;  // as recorded on a PS4
        r.last_frame_ms = 20033;
        r.frames = r.expected_frames = 600;
        r.audio_blocks = r.expected_audio_blocks = 937;
        r.longest_gap_us = 40000;
        for (int i = 0; i < 600; ++i) r.sync.add(offset_us + drift_us * i);
        return r;
    };
    CHECK(player::judge(good(), problems) == Verdict::Pass && problems.empty());

    // The old rule accepted this: 60 frames, then stopped by hand.
    player::Run r = good();
    r.finished = false;
    r.interrupted = true;
    r.frames = 60;
    CHECK(player::judge(r, problems) == Verdict::Incomplete && problems.empty());
    r.audio_errors = 1;  // an error counts even in an interrupted run
    CHECK(player::judge(r, problems) == Verdict::Fail);

    const auto fails = [&](auto change) {
        player::Run bad = good();
        change(bad);
        return player::judge(bad, problems) == Verdict::Fail && problems.size() == 1;
    };
    CHECK(fails([](auto& x) { x.finished = false; }));
    CHECK(fails([](auto& x) { x.finished = false; x.error = "sceAvPlayerInit"; }));
    CHECK(fails([](auto& x) { x.frames = 560; }));
    CHECK(fails([](auto& x) { x.audio_blocks = 0; }));
    // Inactive too early, although enough frames were counted.
    CHECK(fails([](auto& x) { x.last_frame_ms = 19700; }));
    CHECK(fails([](auto& x) { x.longest_gap_us = 300000; }));
    CHECK(fails([](auto& x) { x.sync = {}; }));
    CHECK(fails([&](auto& x) { x.sync = good(150000).sync; }));
    CHECK(fails([&](auto& x) { x.sync = good(-150000).sync; }));
    CHECK(fails([&](auto& x) { x.sync = good(0, 300).sync; }));  // drifts to 180 ms
    r = good();
    r.sync.add(400000);  // one late frame is not a sync problem
    CHECK(player::judge(r, problems) == Verdict::Pass);
}

void test_block_cache() {
    std::vector<uint8_t> file(100000);
    std::mt19937 rng(3);
    for (auto& b : file) b = rng();
    network::BlockCache cache(1000, 6, 3);
    cache.set_file_size(file.size());
    int fetched = 0;
    const auto fetch = [&](bool ok = true) {
        uint64_t block = 0;
        uint32_t count = 0;
        if (!cache.next(block, count)) return false;
        CHECK(count > 0);
        for (; count > 0; --count, ++block) {
            uint8_t* to = cache.begin(block);
            CHECK(to && cache.length(block) > 0 && cache.wanted(block));
            std::memcpy(to, &file[block * 1000], cache.length(block));
            cache.finish(block, ok);
            ++fetched;
        }
        return true;
    };
    uint8_t byte = 0;
    CHECK(cache.read(5000, &byte, 1) == 0 && cache.begin(5));
    CHECK(cache.read(5000, &byte, 1) == 0);  // hidden while loading
    cache.finish(5, false);
    // Random reads, like a player that seeks, always return the right bytes.
    std::vector<uint8_t> out(5000);
    for (int i = 0; i < 2000; ++i) {
        const uint64_t at = rng() % file.size();
        uint32_t want = std::min<uint64_t>(1 + rng() % out.size(), file.size() - at), have = 0;
        while (have < want) {
            const uint32_t n = cache.read(at + have, out.data() + have, want - have);
            if (n == 0) CHECK(fetch(rng() % 10 != 0));  // some fetches fail
            have += n;
        }
        CHECK(std::memcmp(out.data(), &file[at], want) == 0);
    }
    // Sequential reading fetches each block once and then stops.
    network::BlockCache fresh(1000, 6, 3);
    cache = fresh;
    cache.set_file_size(file.size());
    fetched = 0;
    for (uint64_t at = 0; at < file.size();) {
        const uint32_t n = cache.read(at, out.data(), 700);
        if (n == 0) while (fetch()) {}
        at += n;
    }
    CHECK(fetched == 100 && !fetch());
    CHECK(cache.read(file.size(), out.data(), 1) == 0);

    // As in RemoteFile: a film read from the start to its end needs few requests, and a
    // reader that only looks at a place far away does not cause much to be fetched.
    network::BlockCache film(10, 48, 32);
    film.set_file_size(14200);  // 1420 blocks
    int requests = 0, blocks = 0;
    const auto fill = [&] {
        uint64_t block = 0;
        for (uint32_t count = 0; film.next(block, count); ++requests)
            for (; count > 0; --count, ++block, ++blocks) {
                CHECK(film.begin(block));
                film.finish(block, true);
            }
    };
    uint8_t ten[10];
    CHECK(film.read(14000, ten, 10) == 0);
    fill();
    CHECK(blocks <= 6 && film.read(14000, ten, 10) == 10);
    requests = blocks = 0;
    for (uint64_t at = 0; at < 14200; at += 10)
        while (film.read(at, ten, 10) == 0) fill();
    CHECK(blocks >= 1415 && blocks <= 1425 && requests < 200);
    // The usual case: it is filled up again after every block.
    film = network::BlockCache(10, 48, 32);
    film.set_file_size(14200);
    requests = blocks = 0;
    for (uint64_t at = 0; at < 14200; at += 10) {
        while (film.read(at, ten, 10) == 0) fill();
        fill();
    }
    CHECK(blocks == 1420 && requests < 200);
    // Every place is being filled: no memory is given away twice.
    film = network::BlockCache(10, 4, 2);
    film.set_file_size(14200);
    for (uint64_t b = 0; b < 4; ++b) CHECK(film.begin(b));
    CHECK(!film.begin(4));

    network::ContentRange r;
    const auto range = [&](const char* text) {
        return network::parse_content_range(text, std::strlen(text), r);
    };
    CHECK(range("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-9/3075427\r\nX: 1/2\r\n") &&
          r.first == 0 && r.last == 9 && r.total == 3075427);
    CHECK(range("content-range:bytes  5-11/12") && r.first == 5 && r.last == 11 && r.total == 12);
    for (const char* bad : {"Content-Range: bytes 9-5/12", "Content-Range: bytes 0-12/12", "Content-Range: bytes */12",
                            "Content-Range: bytes 0-9/99999999999999999999999", "Content-Range: items 0-9/12",
                            "Content-Range: bytes 0-/12", "Content-Range:"})
        CHECK(!range(bad));
    CHECK(!range("HTTP/1.1 200 OK\r\nX: 1/2\r\n") && !range("Content-Range: bytes 0-9/*\r\n"));
    CHECK(!range("Content-Range: bytes\r\nX: 1/2\r\n") && !range(""));
}

// Decodes `times` (in decoding order) with a decoder that is `delay` pictures late
// and loses picture `lost`. Returns what is shown.
std::vector<uint64_t> play_order(const std::vector<uint64_t>& times, size_t delay, size_t lost) {
    player::FrameOrder order;
    std::vector<uint64_t> shown;
    size_t announced = 0;
    for (size_t unit = 0; unit < times.size() + delay; ++unit) {
        for (; announced < times.size() && announced <= unit + player::FrameOrder::kLookAhead; ++announced)
            order.announce(times[announced]);
        if (unit >= delay && unit - delay != lost)
            order.add(times[unit - delay], static_cast<int>(unit - delay));
        CHECK(order.held() <= player::FrameOrder::kLookAhead + 1);
        for (int id = 0; order.next(id);) shown.push_back(times[static_cast<size_t>(id)]);
    }
    return shown;
}

void test_frame_order() {
    std::mt19937 rng(5);
    for (int round = 0; round < 200; ++round) {
        // Groups of B-frames, each preceded by the picture they refer to.
        std::vector<uint64_t> times;
        uint64_t start = 1000;
        while (times.size() < 200) {
            const uint64_t b = rng() % 16;
            times.push_back(start + b);
            std::vector<uint64_t> group;
            for (uint64_t i = 0; i < b; ++i) group.push_back(start + i);
            std::shuffle(group.begin(), group.end(), rng);
            times.insert(times.end(), group.begin(), group.end());
            start += b + 1;
        }
        auto want = times;
        std::sort(want.begin(), want.end());
        CHECK(play_order(times, rng() % 5, SIZE_MAX) == want);
        // A lost picture delays the others but does not stop them for good.
        const size_t lost = rng() % 100;
        want.erase(std::find(want.begin(), want.end(), times[lost]));
        const auto shown = play_order(times, 3, lost);
        CHECK(shown.size() == want.size() && shown == want);
    }
}

void test_arabic() {
    const auto check = [](const std::string& text, const std::vector<uint32_t>& want) { CHECK(ui::visual_order(text) == want); };
    check("abc (1)", {'a', 'b', 'c', ' ', '(', '1', ')'});
    // Salam: Seen initial, Lam with Alef final, Meem isolated; from right to left.
    check("\u0633\u0644\u0627\u0645", {0xFEE1, 0xFEFC, 0xFEB3});
    // The same with a vowel mark and a number, which keeps its direction.
    check("\u0633\u064E\u0644\u0627\u0645 12", {'1', '2', ' ', 0xFEE1, 0xFEFC, 0xFEB3, 0x064E});
    // Brackets turn around, Latin words do not.
    check("(\u0628) ok", {'o', 'k', ' ', '(', 0xFE8F, ')'});
    check("ok \u0628\u0628!", {'o', 'k', ' ', 0xFE90, 0xFE91, '!'});
    // Persian: the invisible separator ends the joining.
    check("\u06CC\u200C\u062E", {0xFEA5, 0xFBFC});
    CHECK(ui::visual_order("").empty());
    // An invisible mark keeps a full stop with its Latin sentence, or a line from right to left.
    check("\u0628 ok.", {'.', 'o', 'k', ' ', 0xFE8F});
    check("\u0628 \u200Eok.\u200E", {'o', 'k', '.', ' ', 0xFE8F});
    check("\u200Fok, 1", {'o', 'k', ',', ' ', '1'});
    check("\u200Fok\u200F, 1", {'1', ' ', ',', 'o', 'k'});
    check("\u200Eab\u200E", {'a', 'b'});
    // Whole lines, checked against another implementation (python-bidi): what is seen, in letters.
    const auto seen = [](const std::string& text) {
        std::string out;
        for (const uint32_t c : ui::visual_order(text)) {
            if (c < 0x80) out += static_cast<char>(c);
            else out += c == 0x060C ? ',' : 'n';
        }
        return out;
    };
    const std::string n = "\u0628", nn = "\u0628 \u0628";
    CHECK(seen(n + " Big Buck Bunny (2008) " + n) == "n Big Buck Bunny (2008) n");
    CHECK(seen("The film " + n + " (1976) is long.") == "The film (1976) n is long.");
    CHECK(seen(n + " (www.a.com/b) " + n + ".") == ".n (www.a.com/b) n");
    CHECK(seen(n + " https://a.com/b?x=1 " + n) == "n https://a.com/b?x=1 n");
    CHECK(seen(n + " \"The Matrix\" (1999) " + n + "!") == "!n The Matrix\" (1999)\" n");
    CHECK(seen(n + " (" + n + " [" + nn + "]) " + n) == "n ([n n] n) n");
    CHECK(seen("(" + n + ") hello (world)") == "hello (world) (n)");
    CHECK(seen("a (" + n + ") c") == "a (n) c" && seen(n + " (a) " + n) == "n (a) n");
    CHECK(seen(n + " 10:30 " + n + " 12:45") == "12:45 n 10:30 n");
    CHECK(seen("S01E05 - " + n + " 5") == "S01E05 - 5 n");
    CHECK(seen(n + " 1.5 GB, 50% " + n) == "n GB, 50% 1.5 n");  // the number belongs to the Arabic before it
    CHECK(seen(n + "\u060C a.") == ".a ,n");
    // Vowel marks stay on their letter, also when Lam and Alef become one.
    check("\u0628\u064E\u0628\u0651\u0650", {0xFE90, 0x0651, 0x0650, 0xFE91, 0x064E});
    check("\u0644\u064E\u0627", {0xFEFB, 0x064E});
    CHECK(ui::is_over_letter(0x0651) && !ui::is_over_letter(0x0628));
}

// Every text a person can read in Arabic.
void test_words() {
    using ui::tr;
    CHECK(!ui::arabic() && tr("Settings") == "Settings" && ui::comma() == ", " && ui::isolated("a.") == "a.");
    ui::set_console_arabic(true);
    CHECK(ui::arabic());
    ui::set_language("en");
    CHECK(!ui::arabic());
    ui::set_console_arabic(false);
    ui::set_language("ar");
    CHECK(ui::arabic() && tr("Settings") != "Settings" && tr("Some Film") == "Some Film" && tr("").empty());

    const auto has = [](const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; };
    // The number inside stays, no English word does.
    for (const std::string text : {"Season 7", "7 episodes", "7 of 7 can be played here", "None of these 7 can be played here", "no answer from 7 add-ons", "7 min left",
                                   "2x7, 7 min left", "2x7, next", "7 Mar 2026", "about 7.5 Mbit/s", "7 sharing", "left at 1:07 of 2:07", "USB disk 7", "Delay +0.70 s", "Size 70%", "+0.70 s",
                                   "Continue from 1:07", "The next episode in 7.   Cross: now.   Circle: stop.", "season 7 of 7", "7 titles in the library", "17 min"}) {
        const std::string arabic = tr(text);
        CHECK(arabic != text && has(arabic, "7") && !has(arabic, "{"));
        for (const char* const word : {"of", "min", "left", "next", "add-ons", "episode", "these", "disk", "Mar", "in"}) CHECK(!has(arabic, word));
    }
    CHECK(has(tr("Could not sign in. HTTP 404"), "HTTP 404") && has(tr("Cannot be played here: YouTube"), "YouTube"));
    CHECK(!has(tr("Cannot be played here: not supported yet"), "yet"));
    CHECK(has(tr("Square again removes Films (2020) from your account, on all devices."), "\u200EFilms (2020)\u200E"));
    CHECK(tr("AV1: this console cannot play it") != "AV1: this console cannot play it" && tr("Sound: Arabic") != "Sound: Arabic");
    for (const auto& name : app::language_names()) CHECK(tr(name) != name);
    for (const auto cause : {network::Cause::Dns, network::Cause::Connection, network::Cause::Timeout, network::Cause::Certificate, network::Cause::Tls})
        CHECK(tr(network::plain_reason(0, cause)) != network::plain_reason(0, cause));
    for (const int status : {403, 404, 429, 503}) CHECK(tr(network::plain_reason(status, network::Cause::None)) != network::plain_reason(status, network::Cause::None));
    for (const int known : {0, 9})
        for (const int connected : {0, 1, 9})
            for (const int giving : {0, 1, 9})
                for (const uint32_t silent : {0u, 9000u})
                    for (const auto state : {torrent::State::Searching, torrent::State::Ready}) {
                        torrent::Stats s;
                        s.state = state, s.known = known, s.connected = connected, s.giving = giving, s.silent_ms = silent;
                        const std::string text = torrent::status_text(s, giving ? 1e6 : 0);
                        CHECK(tr(text) != text && !has(tr(text), "people") && !has(tr(text), "person") && !has(tr(text), "film"));
                    }
    for (const uint32_t peers : {0u, 1u, 9u}) CHECK(!has(tr(stremio::stats_text({peers, 1e6})), "server"));

    // Whole sentences in the sources, so that a new one is not forgotten: every file of the
    // screens, and those whose texts end there.
    std::vector<std::string> files{"src/input/keyboard_ps4.cpp", "src/network/http_error.cpp", "src/player/demuxer.cpp", "src/player/engine_ps4.cpp",
                                   "src/stremio/content.cpp", "src/torrent/link.cpp", "src/torrent/torrent.cpp",
                                   "core/src/env.rs", "core/src/lib.rs", "core/src/server.rs", "core/src/view.rs"};
    // They stay English: for finding out what is wrong.
    const std::vector<std::string> technical{"crash_ps4.cpp", "libc_ps4.cpp", "log_ps4.cpp", "m0_screen.cpp", "test_screen_ps4.cpp"};
    for (const auto& file : std::filesystem::directory_iterator(SOURCE_DIR "/src/app"))
        if (const std::string name = file.path().filename().string(); file.path().extension() == ".cpp" && std::find(technical.begin(), technical.end(), name) == technical.end())
            files.push_back("src/app/" + name);
    CHECK(files.size() >= 18);
    // Names, and texts for the log or for other programs.
    const std::vector<std::string> not_shown{"PerDay", "Cast", "Stremio", "Options", "English", "System Volume Information", "BitTorrent protocol", "Content-Type", "Local Files", "Open Films", "OpenSubtitles v3",
                                             "Playback", "YouTube", "Videodec2 functions", "Videodec2 handle"};
    int seen = 0, missing = 0;
    for (const std::string& name : files) {
        std::ifstream file(std::string(SOURCE_DIR "/") + name);
        CHECK(file.good());
        for (std::string line; std::getline(file, line);) {
            if (has(line, "#[cfg(test)]")) break;
            if (const size_t comment = line.find("// "); comment != std::string::npos) line.resize(comment);
            if (has(line, "#include") || has(line, "log(") || has(line, "logf(") || has(line, "expect(")) continue;
            // The panel with numbers.
            if (name == "src/app/player_view.cpp" && (line.find("            {") == 0 || has(line, "return {{"))) continue;
            const bool fails = has(line, "fail(\"") || has(line, "give_up(\"");
            for (size_t from = line.find('"'); from != std::string::npos; from = line.find('"', from + 1)) {
                const size_t end = line.find('"', from + 1);
                if (end == std::string::npos) break;
                std::string text = line.substr(from + 1, end - from - 1);
                from = end;
                if (const size_t place = text.find("{}"); place != std::string::npos) text.replace(place, 2, "X1");
                // Parts of sentences are above.
                const bool sentence = text.size() > 2 && text[0] >= 'A' && text[0] <= 'Z' && ((text[1] >= 'a' && text[1] <= 'z') || text[1] == ' ');
                const bool failure = fails && std::count(text.begin(), text.end(), ' ') >= 2;
                if ((!sentence && !failure) || text.back() == ' ' || has(text, "%") || has(text, "\\") || has(text, "Language / ")) continue;
                if (std::find(not_shown.begin(), not_shown.end(), text) != not_shown.end()) continue;
                ++seen;
                if (tr(text) != text) continue;
                ++missing;
                std::printf("not translated in %s: %s\n", name.c_str(), text.c_str());
            }
        }
    }
    CHECK(seen > 250 && missing == 0);

    // From right to left, a text ends where it would have begun.
    std::vector<uint32_t> pixels(200 * 40);
    ui::Canvas c(pixels.data(), 200, 40, 200);
    c.mirror(0, 200);
    c.rect(10, 0, 20, 1, 0x112233);
    CHECK(pixels[169] == 0 && pixels[170] != 0 && pixels[189] != 0 && pixels[190] == 0);
    c.mirror(100, 100);  // only this half
    c.clip(100, 0, 50, 40);
    c.rect(100, 2, 100, 1, 0x112233);
    CHECK(pixels[2 * 200 + 149] == 0 && pixels[2 * 200 + 150] != 0 && pixels[2 * 200 + 199] != 0);
    c.no_mirror();
    c.no_clip();
    c.rect(0, 4, 1, 1, 0x112233);
    CHECK(pixels[4 * 200] != 0 && pixels[4 * 200 + 199] == 0);
    std::ifstream file(SOURCE_DIR "/assets/fonts/Gontserrat-Regular.ttf", std::ios::binary);
    const std::vector<uint8_t> data{std::istreambuf_iterator<char>(file), {}};
    ui::Font font;
    CHECK(font.load(data));
    std::fill(pixels.begin(), pixels.end(), 0);
    c.mirror(0, 200);
    CHECK(c.text(font, 20, 30, 20, 0xFFFFFF, "abc") == 20 + ui::Canvas::measure(font, 20, "abc"));
    int first = 200, last = 0;
    for (int i = 0; i < 200 * 40; ++i)
        if (pixels[static_cast<size_t>(i)] & 0xFFFFFF) first = std::min(first, i % 200), last = std::max(last, i % 200);
    CHECK(last <= 180 && last > 174 && first >= 180 - ui::Canvas::measure(font, 20, "abc"));
    ui::set_language("");
}

void test_web() {
    using namespace network;
    const std::string headers = "HTTP/1.1 302 Found\r\nX-Location: no\r\nlocation:  https://b/x \r\nEmpty:\r\nLast: 1";
    CHECK(header_value(headers, "Location") == "https://b/x");
    CHECK(header_value(headers, "Empty").empty() && header_value(headers, "None").empty());
    CHECK(header_value(headers, "last") == "1");
    CHECK(server_of("https://a.b:8/c?d=/") == "https://a.b:8" && server_of("https://a?x") == "https://a");
    CHECK(redirect_target("https://a/b/c?q=1", "https://d/e") == "https://d/e");
    CHECK(redirect_target("https://a/b/c?q=1", "/e") == "https://a/e");
    CHECK(redirect_target("https://a/b/c?q=/1", "e?f=g:h") == "https://a/b/e?f=g:h");
    CHECK(redirect_target("https://a", "e") == "https://a/e");
    CHECK(redirect_target("https://a/b", "//c/d") == "https://c/d");
    // RFC 3986, section 5.4: every example that is no other kind of address.
    const std::pair<const char*, const char*> examples[] = {
        {"g", "/b/c/g"}, {"./g", "/b/c/g"}, {"g/", "/b/c/g/"}, {"/g", "/g"}, {"?y", "/b/c/d;p?y"}, {"g?y", "/b/c/g?y"},
        {"#s", "/b/c/d;p?q#s"}, {"g#s", "/b/c/g#s"}, {"g?y#s", "/b/c/g?y#s"}, {";x", "/b/c/;x"}, {"g;x", "/b/c/g;x"},
        {"g;x?y#s", "/b/c/g;x?y#s"}, {".", "/b/c/"}, {"./", "/b/c/"}, {"..", "/b/"}, {"../", "/b/"}, {"../g", "/b/g"},
        {"../..", "/"}, {"../../", "/"}, {"../../g", "/g"}, {"../../../g", "/g"}, {"../../../../g", "/g"},
        {"/./g", "/g"}, {"/../g", "/g"}, {"g.", "/b/c/g."}, {".g", "/b/c/.g"}, {"g..", "/b/c/g.."}, {"..g", "/b/c/..g"},
        {"./../g", "/b/g"}, {"./g/.", "/b/c/g/"}, {"g/./h", "/b/c/g/h"}, {"g/../h", "/b/c/h"},
        {"g;x=1/./y", "/b/c/g;x=1/y"}, {"g;x=1/../y", "/b/c/y"}, {"g?y/./x", "/b/c/g?y/./x"},
        {"g?y/../x", "/b/c/g?y/../x"}, {"g#s/../x", "/b/c/g#s/../x"}};
    for (const auto& [to, want] : examples) CHECK(redirect_target("https://a/b/c/d;p?q", to) == std::string("https://a") + want);
    CHECK(looks_like_playlist("#EXTM3U\n") && looks_like_playlist("\xEF\xBB\xBF#EXTM3U") && !looks_like_playlist("#EXT") && !looks_like_playlist(""));
    CHECK(looks_like_page(" \n<html>") && looks_like_page("{}") && looks_like_page("") && !looks_like_page(std::string("\0\0\0 ftyp", 8)));
    CHECK(absolute_playlist("?token=1\r\n../s.ts?a=/../b", "https://a/v/x/i.m3u8?k=2") ==
          "https://a/v/x/i.m3u8?token=1\r\nhttps://a/v/s.ts?a=/../b");
    // Never away from encryption, nor to anything that is not the web.
    for (const char* bad : {"http://a/b", "HTTP://a/b", "file:///etc/passwd", "ftp://a", ""})
        CHECK(redirect_target("https://a/b", bad).empty());
    CHECK(absolute_playlist("#EXTM3U\n#EXT-X-KEY:METHOD=AES-128,URI=\"k\",IV=1\npart1.ts\r\n\nhttps://z/2.ts", "https://a/b/c.m3u8") ==
          "#EXTM3U\n#EXT-X-KEY:METHOD=AES-128,URI=\"https://a/b/k\",IV=1\nhttps://a/b/part1.ts\r\n\nhttps://z/2.ts");
}

void test_patience() {
    using network::Cause;
    // No answer, one cut off and a busy server may pass. A refusal does not.
    for (const Cause c : {Cause::Dns, Cause::Connection, Cause::Timeout, Cause::Tls, Cause::Other}) CHECK(network::may_pass(0, -1, c));
    CHECK(!network::may_pass(0, -1, Cause::Certificate));
    CHECK(network::may_pass(206, -1, Cause::Connection) && !network::may_pass(206, 0, Cause::None));
    for (const int status : {408, 429, 500, 503}) CHECK(network::may_pass(status, 0, Cause::None));
    for (const int status : {200, 302, 403, 404, 410, 416}) CHECK(!network::may_pass(status, 0, Cause::None));

    network::Patience p;
    CHECK(!p.failing() && p.failing_ms(5000) == 0);
    uint64_t now = 1000;
    for (const uint32_t wait : {0, 500, 1000, 2000, 4000, 4000, 4000}) CHECK(p.failed(now += 10) == wait);
    CHECK(p.failing_ms(now) == 60);
    for (int i = 0; i < 1000; ++i) CHECK(p.failed(now) == 4000);
    p.worked();
    CHECK(!p.failing() && p.failed(now) == 0 && p.failing_ms(now + 7) == 7);
    CHECK(network::opening_limit_ms(false, 0) < network::opening_limit_ms(false, 429));
    CHECK(network::opening_limit_ms(true, 0) == network::kNoNetworkMs && network::opening_limit_ms(true, 500) == network::kLostNetworkMs);
    CHECK(network::is_busy(429) && network::is_busy(503) && !network::is_busy(500) && !network::is_busy(0));
    CHECK(network::busy_pause_ms(0) == 3000 && network::busy_pause_ms(5) == 5000 && network::busy_pause_ms(60) == 10000);
    CHECK(network::retry_after("HTTP/1.1 429 x\r\nRetry-After: 60\r\n") == 60 && network::retry_after("X: 1") == 0);
    CHECK(network::retry_after("Retry-After: Fri, 25 Dec 2026 20:35:57 GMT") == 0);
    CHECK(network::retry_after("Retry-After: 99999999999999") == 86400);
}

void test_files() {
    char folder[] = "/tmp/stremio-test-XXXXXX";
    CHECK(mkdtemp(folder));
    const std::string path = std::string(folder) + "/data";
    CHECK(platform::make_folder(path) && platform::make_folder(path));
    std::string text;
    CHECK(!platform::read_file(path + "/a", text));
    const std::string large(200000, 'x');
    CHECK(platform::replace_file(path + "/a", large) && platform::read_file(path + "/a", text) && text == large);

    const network::DiskCache cache(path, 1);  // every address has the same place
    int64_t at = 0;
    CHECK(cache.store("https://a", "one", 7) && cache.load("https://a", text, at) && text == "one" && at == 7);
    CHECK(!cache.load("https://b", text, at));
    CHECK(cache.store("https://a", "safe", 9, true) && cache.load("https://a", text, at) && text == "safe" && at == 9 && platform::file_size(path + "/00000.new") <= 0);
    CHECK(cache.store("https://b", "", 8) && cache.load("https://b", text, at) && text.empty());
    CHECK(!cache.load("https://a", text, at));
    // Damaged or cut off files count as missing.
    CHECK(cache.store("https://a", "one", 7) && platform::read_file(path + "/00000", text));
    for (size_t i = 0; i < text.size(); ++i) {
        std::string broken = text, other;
        broken[i] = static_cast<char>(broken[i] ^ 0x41);
        CHECK(platform::write_file(path + "/00000", broken));
        // Only the time may differ unnoticed.
        CHECK(!cache.load("https://a", other, at) || other == "one");
        CHECK(platform::write_file(path + "/00000", text.substr(0, i)) && !cache.load("https://a", other, at));
    }
    CHECK(!network::DiskCache("", 5).store("https://a", "one", 7));
    for (const char* name : {"/a", "/00000"}) platform::remove_file(path + name);
    rmdir(path.c_str());
    rmdir(folder);
}

void test_images() {
    // tests/pictures: 40x20, left half red, right half blue.
    for (const char* name : {"half.jpg", "half.png", "half.webp"}) {
        const auto data = read(std::string(SOURCE_DIR) + "/tests/pictures/" + name);
        const std::string file(data.begin(), data.end());
        ui::Image image;
        for (const auto& [w, h] : {std::pair{40, 20}, {10, 10}, {200, 30}, {1, 1}, {7, 300}}) {
            CHECK(ui::decode_image(file, w, h, image) && image.width == w && image.height == h);
            CHECK(image.pixels.size() == static_cast<size_t>(w * h));
            if (w < 10) continue;  // only the middle is left, where both meet
            const uint32_t left = image.pixels[0], right = image.pixels.back();
            CHECK((left >> 16 & 0xFF) > 200 && (left & 0xFF) < 60 && (right & 0xFF) > 200 && (right >> 16 & 0xFF) < 60);
        }
        for (size_t size = 0; size < file.size(); size += 7) ui::decode_image(file.substr(0, size), 20, 20, image);
        CHECK(!ui::decode_image(file.substr(0, 10), 20, 20, image));
    }
    ui::Image image;
    CHECK(!ui::decode_image("", 5, 5, image) && !ui::decode_image("<html>", 5, 5, image));

    // The name of a film: 20x10 in the middle of 40x20, nothing around it.
    const auto logo = [&](const char* name, int w, int h) {
        const auto data = read(std::string(SOURCE_DIR) + "/tests/pictures/" + name);
        return ui::decode_logo(std::string(data.begin(), data.end()), w, h, image);
    };
    for (const auto& [w, h] : {std::pair{100, 20}, {40, 200}}) {
        CHECK(logo("logo.png", w, h) && image.clear && image.width == 40 && image.height == 20 && image.pixels.size() == 800);
        CHECK((image.pixels[20 * 10 + 20] >> 24) > 250 && (image.pixels[20 * 10 + 20] & 0xFF) > 250);
    }
    // Nobody could read it, and a box is no name.
    CHECK(logo("logo-dark.png", 100, 20) && image.width == 0);
    CHECK(logo("logo-box.png", 100, 20) && image.width == 0);
    CHECK(!ui::decode_logo("<html>", 5, 5, image));
}

// Round corners, pictures of another size and those one can see through.
void test_round() {
    constexpr int kW = 64, kH = 48;
    std::vector<uint32_t> pixels(kW * kH);
    ui::Canvas c(pixels.data(), kW, kH, kW);
    const auto at = [&](int x, int y) { return pixels[static_cast<size_t>(y * kW + x)] & 0xFFFFFF; };
    c.rect(0, 0, kW, kH, 0);
    c.round(10, 10, 40, 30, 10, 0xFFFFFF);
    CHECK(at(10, 10) == 0 && at(49, 10) == 0 && at(10, 39) == 0 && at(49, 39) == 0);
    CHECK(at(30, 10) == 0xFFFFFF && at(10, 25) == 0xFFFFFF && at(49, 25) == 0xFFFFFF && at(30, 39) == 0xFFFFFF && at(9, 25) == 0 && at(50, 25) == 0 && at(30, 40) == 0);
    for (int y = 10; y < 40; ++y)
        for (int x = 10; x < 50; ++x) CHECK(at(x, y) == at(59 - x, y) && at(x, y) == at(x, 49 - y));
    // Only its edge.
    c.rect(0, 0, kW, kH, 0);
    c.round(10, 10, 40, 30, 10, 0xFFFFFF, 256, 3);
    CHECK(at(30, 12) == 0xFFFFFF && at(30, 13) == 0 && at(12, 25) == 0xFFFFFF && at(13, 25) == 0 && at(47, 25) == 0xFFFFFF && at(46, 25) == 0 && at(30, 25) == 0);
    // A picture, as it is and larger; partly outside, and mirrored.
    ui::Image image;
    image.width = 20, image.height = 10;
    image.pixels.assign(200, 0xFF4080C0u);
    for (const auto& [w, h] : {std::pair{20, 10}, {33, 21}, {7, 5}}) {
        for (const bool mirror : {false, true}) {
            c.rect(0, 0, kW, kH, 0);
            if (mirror) c.mirror(0, kW);
            c.image(8, 8, w, h, image, 4);
            const int x = mirror ? kW - 8 - w : 8;
            CHECK(at(x, 8) != 0x4080C0 && at(x + w / 2, 8 + h / 2) == 0x4080C0 && at(x + w, 8 + h / 2) == 0 && at(x + w / 2, 8 + h) == 0);
            c.image(-5, -5, w, h, image, 4);
            c.image(kW - 3, kH - 3, w, h, image, 4);
            c.round(-9, kH - 4, 30, 30, 9, 0xFFFFFF, 100, 2);
            c.no_mirror();
        }
    }
    // Half of it is seen through.
    image.clear = true;
    image.pixels.assign(200, 0x80800000u);
    c.rect(0, 0, kW, kH, 0x0000FF);
    c.image(0, 0, image);
    CHECK((at(5, 5) >> 16) == 0x80 && (at(5, 5) & 0xFF) >= 0x7C && (at(5, 5) & 0xFF) <= 0x80);
    image.pixels.assign(200, 0);
    c.image(20, 0, image);
    CHECK(at(25, 5) == 0x0000FF);
}

void test_timing() {
    using player::Cue;
    // Lines as in a film: from 1 to 9 seconds apart, never the same way twice.
    const auto film = [](uint32_t seed, size_t lines) {
        std::vector<Cue> cues;
        int64_t at = 30 * 1000000;
        for (size_t i = 0; i < lines; ++i) {
            seed = seed * 1103515245u + 12345u;
            at += 1000000 + (seed >> 16) % 8000 * 1000;
            Cue c;
            c.start_us = at, c.end_us = at + 900000, c.text = "x";
            cues.push_back(c);
        }
        return cues;
    };
    // Every third line is missing, the others are `by` later in a film `scale` times as long.
    const auto other = [](const std::vector<Cue>& from, double scale, int64_t by) {
        std::vector<Cue> cues;
        for (size_t i = 0; i < from.size(); ++i) {
            if (i % 3 == 1) continue;
            Cue c = from[i];
            c.start_us = static_cast<int64_t>(static_cast<double>(c.start_us) * scale) + by, c.end_us = c.start_us + 900000;
            cues.push_back(c);
        }
        return cues;
    };
    const auto reference = film(7, 900);
    for (const int64_t by : {0ll, 2500000ll, -55600000ll, 100000000ll}) {
        auto cues = other(reference, 1, by);
        const auto t = player::compare_times(cues, reference);
        CHECK(t.fits && t.scale == 1 && std::llabs(t.shift_us + by) < 60000 && t.changes() == (by != 0));
        player::change_times(cues, t);
        CHECK(std::llabs(cues[100].start_us - reference[150].start_us) < 60000);
    }
    for (const double scale : {25 / 23.976, 23.976 / 25, 24 / 23.976}) {  // a film for television is shorter
        auto cues = other(reference, 1 / scale, -3000000);
        const auto t = player::compare_times(cues, reference);
        CHECK(t.fits && std::abs(t.scale / scale - 1) < 1e-6);
        player::change_times(cues, t);
        CHECK(std::llabs(cues[500].start_us - reference[750].start_us) < 150000);
    }
    // Another film, too few lines, nothing at all.
    const auto wrong = player::compare_times(film(99, 900), reference);
    CHECK(wrong.compared && !wrong.fits && !wrong.changes());
    CHECK(!player::compare_times(film(7, 50), reference).compared && !player::compare_times({}, reference).compared);
}

void test_translation() {
    using app::Translation;
    using Json = nlohmann::json;
    const std::string hello = "\u0645\u0631\u062d\u0628\u0627";
    const auto make = [](size_t n, const std::string& key) {
        std::vector<player::Cue> cues;
        for (size_t i = 0; i < n; ++i) {
            player::Cue c;
            c.start_us = static_cast<int64_t>(i) * 5000000, c.end_us = c.start_us + 2000000;
            c.text = i % 10 == 9 ? "..." : "Where are you\ngoing, \"Bob\" " + std::to_string(i) + "?";
            cues.push_back(c);
        }
        return Translation(cues, key);
    };
    // As Gemini answers, for those lines of a request that `keep` wants.
    const auto gemini = [&](const Translation::Request& r, const std::function<bool(size_t)>& keep) {
        Json lines = Json::array();
        for (const size_t n : r.lines)
            if (keep(n)) lines.push_back({{"i", n}, {"t", hello + " " + std::to_string(n)}});
        network::Reply reply;
        reply.status = 200;
        reply.body = Json{{"candidates", {{{"content", {{"parts", {{{"text", lines.dump()}}}}}}}}}}.dump();
        return reply;
    };
    const auto failed = [](int status, const std::string& body) {
        network::Reply r;
        r.status = status, r.body = body;
        return r;
    };
    Translation::Request r;
    {
        Translation t = make(400, "SECRET");
        CHECK(t.next(0, r) && r.method == "POST" && r.lines.size() == 60 && r.lines[0] == 0 && r.header == "x-goog-api-key" && r.value == "SECRET");
        CHECK(r.url.find("SECRET") == std::string::npos && r.body.find("SECRET") == std::string::npos);
        CHECK(Json::parse(r.body)["contents"][0]["parts"][0]["text"].get<std::string>().find("Where are you going, ") != std::string::npos);
        // One is missing: asked for again, with those that follow.
        CHECK(t.take(r, gemini(r, [](size_t n) { return n != 5; })) == 0 && t.translated() == 59);
        CHECK(t.cues()[0].text == hello + " 0" && t.cues()[5].text.find("Where") == 0 && t.cues()[9].text == "...");
        CHECK(t.next(0, r) && r.lines[0] == 5);
        t.take(r, gemini(r, [](size_t) { return true; }));
        // 5 minutes ahead, then nothing until the film gets there; a jump goes there at once.
        while (t.next(0, r)) t.take(r, gemini(r, [](size_t) { return true; }));
        CHECK(!t.finished() && t.translated() < 200);
        CHECK(t.next(1500 * 1000000ll, r) && r.lines[0] >= 298 && r.lines[0] <= 300);
        // The next time, but only for the same lines.
        // Kept at once, then once a minute at most, and at the end; only when there is more.
        CHECK(t.worth_saving(90000000, false) && !t.worth_saving(200000000, false) && !t.worth_saving(200000000, true));
        CHECK(t.next(0, r) || t.next(600 * 1000000ll, r));
        t.take(r, gemini(r, [](size_t) { return true; }));
        CHECK(!t.worth_saving(149000000, false) && t.worth_saving(151000000, false));
        CHECK(t.next(900 * 1000000ll, r));
        t.take(r, gemini(r, [](size_t) { return true; }));
        CHECK(!t.worth_saving(152000000, false) && t.worth_saving(152000000, true) && !t.worth_saving(999000000, true));
        Translation again = make(400, "SECRET"), other = make(399, "SECRET");
        CHECK(again.load(t.save()) && again.translated() == t.translated() && again.cues()[5].text == t.cues()[5].text);
        CHECK(!other.load(t.save()) && !other.load("x") && !other.load("{}") && other.translated() == 0);
        for (int64_t at = 0; at < 2000; at += 60)
            while (t.next(at * 1000000, r)) t.take(r, gemini(r, [](size_t) { return true; }));
        CHECK(t.finished() && t.problem().empty() && t.translated() == 360);
    }
    {   // One line is refused, with all that stand beside it.
        Translation t = make(60, "K");
        for (int i = 0; i < 60 && t.next(0, r); ++i) {
            const bool there = std::find(r.lines.begin(), r.lines.end(), 20u) != r.lines.end();
            t.take(r, there ? failed(200, R"({"promptFeedback":{"blockReason":"OTHER"}})") : gemini(r, [](size_t) { return true; }));
        }
        CHECK(t.finished() && t.problem().empty() && t.translated() >= 46 && t.cues()[20].text.find("Where") == 0);
    }
    {   // English back is no translation, nor are lines nobody asked for.
        Translation t = make(5, "K");
        t.next(0, r);
        t.take(r, failed(200, R"({"candidates":[{"content":{"parts":[{"text":"[{\"i\":0,\"t\":\"Hello\"},{\"i\":77,\"t\":\"\u0645\"},{\"i\":-1,\"t\":\"\u0645\"},4]"}]}}]})"));
        CHECK(t.translated() == 0);
    }
    {
        Translation t = make(50, "K");
        t.next(0, r);
        CHECK(t.take(r, failed(429, R"({"error":{"details":[{"quotaId":"PerMinute"},{"retryDelay": "34s"}]}})")) == 34 && !t.finished());
        CHECK(t.take(r, failed(0, "")) >= 5 && !t.finished());
        t.take(r, failed(404, ""));
        CHECK(t.next(0, r) && r.url.find("latest") != std::string::npos);
        t.take(r, failed(429, R"({"quotaId":"GenerateRequestsPerDayPerProject"})"));
        CHECK(t.finished() && !t.problem().empty() && !t.next(0, r));
        Translation wrong = make(50, "K"), away = make(50, "K");
        wrong.next(0, r);
        wrong.take(r, failed(400, "API key not valid"));
        CHECK(wrong.finished());
        Translation fresh = make(50, "K");
        fresh.next(0, r);
        CHECK(fresh.take(r, failed(401, "")) == 20 && !fresh.finished());
        for (int i = 0; i < 6; ++i) {
            CHECK(!away.finished());
            away.take(r, failed(503, ""));
        }
        CHECK(away.finished());
    }
    {   // Without a key.
        Translation t = make(20, "");
        CHECK(t.letters() < Translation::kMostWithoutKey && t.next(0, r) && r.method == "GET" && r.lines.size() == 1 && r.header.empty());
        CHECK(r.url.find("q=Where%20are%20you%20going%2C%20%22Bob%22%200%3F") != std::string::npos);
        const Json reply = {{"responseData", {{"translatedText", "junk"}}}, {"matches", {{{"created-by", "someone"}, {"translation", "x"}}, {{"created-by", "MT!"}, {"translation", hello + " &quot;B&quot;"}}}}};
        t.take(r, failed(200, reply.dump()));
        CHECK(t.cues()[0].text == hello + " \"B\"");
        t.next(0, r);
        t.take(r, failed(429, R"({"responseData":{"translatedText":"MYMEMORY WARNING: YOU USED ALL AVAILABLE FREE TRANSLATIONS FOR TODAY."}})"));
        CHECK(t.finished() && t.translated() == 1 && t.cues()[1].text.find("Where") == 0);
    }
    {   // An email address: the same service, more of it.
        Translation t = make(200, "a+b@example.org"), without = make(200, "");
        CHECK(without.too_long() && !t.too_long() && t.next(0, r) && r.lines.size() == 1);
        CHECK(r.url.find("mymemory") != std::string::npos && r.url.find("&de=a%2Bb%40example.org") != std::string::npos);
        CHECK(make(3000, "a@b.c").too_long() && !make(3000, "K").too_long());
    }
    {   // A track inside the film: its lines come while it is played, not all in order.
        const auto cue = [](double from, const std::string& text) {
            player::Cue c;
            c.start_us = static_cast<int64_t>(from * 1e6), c.end_us = c.start_us + 2000000, c.text = text;
            return c;
        };
        const auto all = [](size_t) { return true; };
        Translation t("K");
        CHECK(!t.finished() && !t.next(0, r) && !t.add({}));
        CHECK(t.add({cue(14, "One"), cue(12, "Two\nlines"), cue(16, "...")}) && !t.next(0, r));  // not near yet
        CHECK(!t.add({cue(12, "Two\nlines")}));  // the engine tells what it has again
        CHECK(t.next(4000000, r) && r.lines == std::vector<size_t>({1, 0}));
        CHECK(t.around(0)[0].text == "Two\nlines");
        // Lines that come while the answer is on its way change nothing.
        CHECK(t.add({cue(13, "Three"), cue(1, "Gone")}));
        CHECK(t.take(r, gemini(r, all)) == 4 && t.translated() == 2 && t.cues()[1].text == hello + " 1");
        CHECK(t.around(0)[0].text == "Gone" && t.around(0)[1].text == hello + " 1" && t.around(0)[2].text == "Three");
        // What was said before goes with it, but is not asked for.
        CHECK(t.next(5000000, r) && r.lines.size() == 1 && r.lines[0] == 3);
        const Json sent = Json::parse(Json::parse(r.body)["contents"][0]["parts"][0]["text"].get<std::string>());
        CHECK(sent.size() == 3 && sent[0]["before"] == "Gone" && sent[1]["before"] == "Two lines" && sent[2]["t"] == "Three");
        t.take(r, gemini(r, all));
        CHECK(!t.next(5000000, r) && !t.finished());
        // The same words again: known. Twice in one picture, or later: asked for once.
        CHECK(t.add({cue(20, "Three")}) && t.translated() == 4 && !t.next(19000000, r));
        t.add({cue(30, "Shadow"), cue(30.5, "Shadow"), cue(31, "Other")});
        CHECK(t.next(25000000, r) && r.lines.size() == 2);
        t.take(r, gemini(r, all));
        CHECK(!t.next(25000000, r) && t.translated() == 7);
        // Many lines do not wait.
        std::vector<player::Cue> many;
        for (int i = 0; i < 20; ++i) many.push_back(cue(120 + i * 0.1, "Line " + std::to_string(i)));
        t.add(many);
        CHECK(t.next(100000000, r) && r.lines.size() == 20);
        CHECK(t.around(0).back().start_us < 120000000 && t.around(400000000).empty() && t.around(130000000).size() > 20);
        // The next time, whatever came first then.
        Translation again("K");
        CHECK(again.load(t.save()) && !again.load("{}") && !again.load("x") && again.translated() == 0);
        CHECK(again.add({cue(12, "Two\nlines"), cue(40, "New")}) && again.translated() == 1 && again.cues()[0].text == hello + " 1");
        // Without a key: line by line, as soon as they are there.
        Translation free("");
        free.add({cue(18, "One"), cue(19, "Two")});
        CHECK(free.next(0, r) && r.method == "GET" && r.lines == std::vector<size_t>{0});
        free.take(r, failed(429, "YOU USED ALL AVAILABLE FREE TRANSLATIONS"));
        CHECK(free.finished() && free.add({cue(21, "Three")}) && !free.next(20000000, r) && free.around(0).size() == 3);
        CHECK(Translation::film_too_long(90 * 60000, "") && !Translation::film_too_long(11 * 60000, "") && Translation::film_too_long(0, ""));
        CHECK(!Translation::film_too_long(90 * 60000, "a@b.c") && Translation::film_too_long(200 * 60000, "a@b.c") && !Translation::film_too_long(200 * 60000, "K"));
    }
    {   // A film of two hours, read 22 seconds ahead, by a service that needs 3 seconds: how many
        // requests, and how many lines are shown in English.
        Translation t("K");
        constexpr double kStep = 0.2;
        size_t requests = 0, late = 0, lines = 0, shown = 0;
        double asked_at = 0, free_at = 0;
        bool waiting = false;
        std::vector<player::Cue> film;
        for (double at = 5; at < 7200; at += lines % 7 == 6 ? 15 : 2.8, ++lines) {
            player::Cue c;
            c.start_us = static_cast<int64_t>(at * 1e6), c.end_us = c.start_us + 2500000, c.text = "Line " + std::to_string(lines);
            film.push_back(c);
        }
        size_t read = 0;
        for (double now = 0; now < 7200; now += kStep) {
            const auto us = static_cast<int64_t>(now * 1e6);
            std::vector<player::Cue> fresh;
            while (read < film.size() && film[read].start_us < us + 22000000) fresh.push_back(film[read++]);
            t.add(fresh);
            if (waiting && now >= asked_at + 3) free_at = now + t.take(r, gemini(r, [](size_t) { return true; })), waiting = false;
            if (!waiting && now >= free_at && t.next(us, r)) waiting = true, asked_at = now, ++requests;
            for (; shown < film.size() && film[shown].start_us <= us; ++shown) late += t.cues()[shown].text.find(hello) != 0;
        }
        std::printf("a track of %zu lines: %zu requests, %zu lines late\n", lines, requests, late);
        CHECK(requests < 600 && late <= 2);
    }
    {   // Which English ones a machine gets.
        using Choice = app::SubtitleChoice;
        const auto track = [](const char* label, bool text) { return Choice{Choice::Kind::Track, 1, "", "English", label, 0, false, text}; };
        const auto file = [](int match) { return Choice{Choice::Kind::File, -1, "https://s/" + std::to_string(match), "English", "x", match, false}; };
        const auto is = [](const std::vector<Choice>& all, const Choice* wanted) {
            const Choice* const got = app::worth_translating(all);
            return wanted ? got && got->same(*wanted) : !got;
        };
        const Choice text = track("In the film", true), drawn = track("In the film", false), forced = track("In the film: Forced", true);
        const Choice same = file(60), other = file(3), unlike = file(-20), wrong = file(-1000);
        CHECK(is({}, nullptr) && is({wrong}, nullptr) && is({forced}, nullptr) && is({drawn}, nullptr));
        CHECK(is({text, other}, &text) && is({text, other, same}, &same) && is({drawn, text}, &text) && is({forced, text}, &text));
        CHECK(is({drawn, other}, &other) && is({drawn, unlike}, nullptr) && is({unlike}, &unlike) && is({other, same}, &same));
    }
    {   // Not the film.
        CHECK(app::far_too_short(60000, 120, false) && app::far_too_short(29 * 60000, 120, false) && !app::far_too_short(31 * 60000, 120, false));
        CHECK(app::far_too_short(60000, 330, true) && !app::far_too_short(22 * 60000, 330, true));
        CHECK(!app::far_too_short(0, 120, false) && !app::far_too_short(60000, 0, false) && !app::far_too_short(60000, 5, true));
    }
    {   // The key stays out of the settings.
        app::KeptSettings kept("key-settings.json", "key-file.txt");
        kept.now.translate = false;
        CHECK(kept.keep_translation_key("  AB-c_9.x\r\n") && kept.translation_key() == "AB-c_9.x" && kept.save());
        std::string text;
        CHECK(platform::read_file("key-settings.json", text) && text.find("AB-c_9") == std::string::npos);
        app::KeptSettings again("key-settings.json", "key-file.txt");
        CHECK(again.translation_key() == "AB-c_9.x" && !again.now.translate);
        platform::remove_file("key-settings.json");
        CHECK(again.keep_translation_key("") && platform::file_size("key-file.txt") == 0 && app::KeptSettings("", "key-file.txt").translation_key().empty());
    }
    {   // By itself nobody gets what a machine made while there is something else.
        app::SubtitleChoice machine{app::SubtitleChoice::Kind::File, -1, "https://s/1", "Arabic", "", 0, true}, real = machine;
        real.machine = false;
        CHECK(!app::choice_for({machine}, "Arabic") && !app::choice_for({machine, real}, "Arabic")->machine && !machine.same(real));
    }
}

void test_source_watch() {
    using app::SourceWatch;
    using V = SourceWatch::Verdict;
    constexpr uint64_t s = 1000 * 1000;
    // Runs from `from` to `to` seconds; when it first said `wanted`, -1: never.
    const auto run = [](SourceWatch& w, SourceWatch::Moment m, int from, int to, V wanted) {
        for (int i = from * 10; i < to * 10; ++i) {
            m.now_us = 7 * s + static_cast<uint64_t>(i) * s / 10;
            if (w.at(m) == wanted) return i / 10;
        }
        return -1;
    };
    SourceWatch::Moment opening, good, waiting;
    good.started = waiting.started = waiting.waiting = true;
    good.ahead_ms = 8000;
    // Opening: a torrent that brings nothing, one that is on its way, a link.
    { SourceWatch w; opening.speed = 20e3; CHECK(run(w, opening, 0, 100, V::Bad) == 20); }
    { SourceWatch w; opening.speed = 900e3; CHECK(run(w, opening, 0, 100, V::Bad) == 45); }
    { SourceWatch w; opening.speed = -1; CHECK(run(w, opening, 0, 100, V::Bad) == 45); }
    // Two hours without trouble. Little arrives while enough is there.
    { SourceWatch w; good.speed = 0, good.needed = 1e6; CHECK(run(w, good, 0, 7200, V::Weak) == -1); }
    // Too slow for the film: said before the picture stops.
    { SourceWatch w; auto m = good; m.speed = 5e5, m.ahead_ms = 3000; CHECK(run(w, m, 0, 60, V::Weak) == 5); }
    // One long wait.
    { SourceWatch w; CHECK(run(w, waiting, 0, 9, V::Bad) == -1); }
    { SourceWatch w; CHECK(run(w, waiting, 0, 60, V::Weak) == 5 && run(w, waiting, 5, 60, V::Bad) == 12); }
    {   // Short waits: two warn, the third is one too many; after three minutes they are forgotten.
        SourceWatch w;
        run(w, waiting, 0, 2, V::Bad);
        CHECK(run(w, good, 2, 30, V::Weak) == -1);
        CHECK(run(w, waiting, 30, 32, V::Weak) == 31);
        CHECK(run(w, good, 32, 100, V::Bad) == -1);
        SourceWatch later = w;
        CHECK(run(w, waiting, 100, 102, V::Bad) == 101);
        CHECK(run(later, good, 100, 215, V::Fine) == 181 || run(later, good, 181, 215, V::Fine) >= 181);
        CHECK(run(later, waiting, 215, 217, V::Weak) == -1);
    }
    {   // After a jump, and in a pause, nothing counts.
        SourceWatch w;
        run(w, good, 0, 10, V::Bad);
        w.jumped(17 * s);
        CHECK(run(w, waiting, 10, 25, V::Weak) == -1 && run(w, waiting, 25, 60, V::Bad) >= 36);
        auto paused = waiting;
        paused.paused = true;
        SourceWatch p;
        CHECK(run(p, paused, 0, 600, V::Weak) == -1 && run(p, paused, 600, 601, V::Bad) == -1);
    }
}

void test_release_match() {
    using stremio::release_match;
    const std::string disc = "Torrentio 1080p Inception.2010.1080p.BluRay.x264-SPARKS.mkv \U0001F464 90", web = "Show.S01E11.1080p.AMZN.WEB-DL.JPN.DDP2.0.H.264-ToonsHub.mkv";
    const int same = release_match(disc, "Inception.2010.1080p.BluRay.x264-SPARKS (23.976)", 23.976), kind = release_match(disc, "Inception.2010.720p.BDRip.XviD-AMIABLE", 23.976),
              dvd = release_match(disc, "Inception.2010.DVDRip.XviD.AC3-ViSiON (23.976)", 23.976);
    CHECK(same > kind && kind > 0 && dvd < 0);
    CHECK(release_match(disc, "Inception.2010.Extended.1080p.BluRay.x264-SPARKS", 0) < same);
    CHECK(release_match(disc, "Inception.2010.BluRay (25.000)", 23.976) < release_match(disc, "Inception.2010.BluRay (23.976)", 23.976));
    CHECK(release_match(disc, "Inception.2010.Blu-Ray", 0) == 30 && release_match(disc, "Inception", 0) == 0 && release_match(disc, "", 0) == 0 && release_match("", "x", 24) == 0);
    // The episode decides before all else.
    for (const char* wrong : {"Show.S01E12.1080p.AMZN.WEB-DL-ToonsHub", "Show 1x10", "Show s02e11", "Show S01 E09 WEB"}) CHECK(release_match(web, wrong, 0) == stremio::kWrongEpisode);
    for (const char* right : {"Show.S01E11.DSNP.WEB-DL-YELLO", "Show 1x11 WEB", "Show - 11 [WEB 1080p]", "Show S01 E11 web"}) CHECK(release_match(web, right, 0) >= 30);
    CHECK(release_match("[Group] Show - 11 [1080p].mkv", "[Group] Show - 11", 0) == 25);
    CHECK(release_match(web, "Show.S01E11.720p.WEB-DL", 0) == release_match(web, "Show.S01E11.WEB", 0));  // "DL" is no group

    const std::string named = stremio::with_release_names(R"({"subtitles":[{"id":"1","lang":"ara","url":"https://s/1","movieReleaseName":"A.B-C","fpsMilli":23976},
        {"id":"2","lang":"ara","url":"https://s/2","subtitleFileName":"d.srt","fpsMilli":0},{"id":"3","lang":"eng","url":"https://s/3","label":"Mine","movieReleaseName":"x"},{"id":"4","movieReleaseName":7},5]})");
    CHECK(named.find("\"label\":\"A.B-C (23.976)\"") != std::string::npos && named.find("\"label\":\"d.srt\"") != std::string::npos && named.find("\"label\":\"Mine\"") != std::string::npos);
    for (const char* other : {"", "x", "[]", "{}", R"({"subtitles":5})", R"({"subtitles":[{"id":"1"}]})"}) CHECK(stremio::with_release_names(other) == other);
}

void test_troubled() {
    using network::Reply;
    constexpr uint64_t s = 1000 * 1000;
    network::Troubled t;
    Reply said;
    const std::string dead = "https://dead.example/a.json", good = "https://good.example/a.json", mine = "https://api.strem.io/api/x";
    // Without a network all fail: nobody is to blame.
    t.answered(dead, {0, "", "DNS"}, 1 * s, 3 * s);
    t.answered(good, {0, "", "DNS"}, 1 * s, 3 * s);
    CHECK(!t.known(dead, said, 4 * s) && !t.known(good, said, 4 * s));
    t.answered(good, {200, "x", ""}, 5 * s, 6 * s);
    CHECK(!t.known(good, said, 7 * s));
    CHECK(t.known("https://dead.example/other", said, 7 * s) && said.status == 0 && said.error == "DNS" && said.body.empty());
    CHECK(t.known(dead, said, 3 * s + t.kSilentUs - 1) && !t.known(dead, said, 3 * s + t.kSilentUs));
    t.forgive();
    CHECK(!t.known(dead, said, 7 * s));
    // Out of order for a shorter time; other answers say nothing about the server.
    t.answered(dead, {503, "x", ""}, 8 * s, 9 * s);
    CHECK(t.known(dead, said, 10 * s) && said.status == 503 && !t.known(dead, said, 9 * s + t.kOutOfOrderUs));
    for (const int status : {200, 403, 404, 429, 500}) {
        t.answered(dead, {status, "", ""}, 8 * s, 9 * s);
        CHECK(!t.known(dead, said, 10 * s));
    }
    // One request is lost while the same server answers others.
    t.answered(dead, {200, "x", ""}, 11 * s, 13 * s);
    t.answered(good, {200, "x", ""}, 11 * s, 14 * s);
    t.answered(dead, {0, "", "timed out"}, 12 * s, 15 * s);
    CHECK(!t.known(dead, said, 16 * s));
    t.answered(dead, {0, "", "timed out"}, 16 * s, 18 * s);
    t.answered(good, {200, "x", ""}, 16 * s, 19 * s);
    CHECK(t.known(dead, said, 20 * s));
    // The account is always asked for.
    t.answered(mine, {0, "", "timed out"}, 1 * s, 2 * s);
    CHECK(!t.known(mine, said, 10 * s));
}

// Answers at once, with content of every kind.
void test_image_loader() {
    // Every address fails twice; "gone" is not there, "broken" is no picture.
    static std::atomic<int> asked{0}, gone{0};
    class Web : public network::Web {
    public:
        network::Reply request(const std::string&, const std::string& url, const std::string&, size_t) override {
            network::Reply r;
            if (url == "gone") {
                ++gone;
                r.status = 404;
            } else if (++asked > 2) {
                r.status = 200;
                r.body = std::string("\211\120\116\107\015\012\032\012\000\000\000\015\111\110\104\122\000\000\000\001\000\000\000\001\010\002\000\000\000\220\167\123\336\000"
                                     "\000\000\014\111\104\101\124\170\234\143\370\317\300\000\000\003\001\001\000\311\376\222\357\000\000\000\000\111\105\116\104\256\102\140\202", 69);
            }
            return r;
        }
    };
    ui::ImageLoader loader([] { return std::make_unique<Web>(); }, "", [](const std::string&) {});
    loader.begin_frame();
    loader.get("a", 2, 2);
    loader.get("gone", 2, 2);
    // The screen stands still: nobody asks again, and it still arrives.
    const uint64_t start = platform::now_us();
    bool arrived = false;
    while (!(arrived = loader.begin_frame()) && platform::now_us() - start < 20000000) platform::sleep_us(2000);
    CHECK(arrived && asked == 3 && gone == 1);
    CHECK(platform::now_us() - start > 9000000);  // 2 and 8 seconds
    const auto image = loader.get("a", 2, 2);
    CHECK(image && image->width == 2);
}

void test_shade() {
    std::vector<uint32_t> pixels(259 * 5), before(259 * 5);
    for (size_t i = 0; i < pixels.size(); ++i) before[i] = pixels[i] = 0xFF000000u | static_cast<uint32_t>(i * 2654435761u >> 8);
    ui::Canvas c(pixels.data(), 259, 5, 259);
    c.shade(1, 0, 257, 5, 0x0F0D20, 205, 256);
    for (int y = 0; y < 5; ++y)
        for (int x = 0; x < 259; ++x) {
            const uint32_t d = before[static_cast<size_t>(y * 259 + x)], k = static_cast<uint32_t>(205 + 51 * y / 4);
            uint32_t want = 0xFF000000u;
            for (const int s : {0, 8, 16}) want |= (((0x0F0D20u >> s & 255) * k + (d >> s & 255) * (256 - k)) >> 8) << s;
            CHECK(pixels[static_cast<size_t>(y * 259 + x)] == (x == 0 || x == 258 ? d : want));
        }
    for (const uint32_t part : {0u, 1u, 100u, 255u, 256u}) {
        const std::vector<uint32_t> other(before.rbegin(), before.rend());
        ui::mix_row(pixels.data(), before.data(), other.data(), 259, part);
        for (size_t x = 0; x < 259; ++x) {
            uint32_t want = 0xFF000000u;
            for (const int s : {0, 8, 16}) want |= (((before[x] >> s & 255) * (256 - part) + (other[x] >> s & 255) * part) >> 8) << s;
            CHECK(pixels[x] == want);
        }
    }
}

class FakeLibrary : public stremio::Library {
public:
    FakeLibrary() : board_(std::make_shared<stremio::Catalogs>()), found_(board_), history_(board_), details_(std::make_shared<stremio::Details>()) {}
    void load_board() override { fill(5, 0); }
    void load_board_rows(int from, int to) override {
        asked.push_back({from, to});
        fill(5, to + 1);
    }
    void search(const std::string& query) override {
        auto c = std::make_shared<stremio::Catalogs>(*board_);
        c->query = query;
        if (query == "nothing") c->rows.clear();
        found_ = c;
        ++version_;
    }
    void open_details(const std::string& type, const std::string& id, const std::string& video) override {
        auto d = std::make_shared<stremio::Details>();
        d->id = id;
        d->type = type;
        d->genres = genres_;
        d->video = type == "movie" ? id : video;
        d->name = "\u0641\u064A\u0644\u0645 " + id;
        d->runtime = "1h 40min";
        d->description = std::string(900, 'd') + "\nsecond \u0633\u0637\u0631";
        if (type == "series")
            for (int n = 0; n < 25; ++n) d->videos.push_back({"v" + std::to_string(n), "Episode", "2020-01-01", n < 20 ? n / 10 + 1 : 0, n % 10 + 1});
        if (!d->video.empty()) {
            d->streams = {{"Add-on", "720p", "a\nb", "https://a/film.mp4", "", {}, false, "g"}, {"Add-on", "", "", "", "torrent", {}, false, ""}};
            d->streams_failed = {"Other"};
        }
        d->resume_ms = d->streams.empty() ? 0 : resume;
        if (resume && d->streams.size() > 1) {
            d->streams[1] = d->streams[0];
            d->streams[1].url = "https://a/second.mp4";
            d->streams[1].last = true;
        }
        for (auto& v : d->videos) v.watched = std::find(seen.begin(), seen.end(), v.id) != seen.end();
        details_ = d;
        ++opened;
        ++version_;
    }
    std::vector<std::string> seen;
    int opened = 0, closed = 0;
    void close_details() override { ++closed; }
    void ahead(const std::string& type, const std::string& id, const std::string& video) override { ahead_.push_back(type + " " + id + " " + video); }
    std::vector<std::string> ahead_;
    void ask_all() override { ++asked_all; }
    int asked_all = 0;
    // What the network does not bring.
    void lose(const std::string& error) {
        auto c = std::make_shared<stremio::Catalogs>(*board_);
        for (auto& row : c->rows) row.progress = stremio::Progress::Failed, row.error = error, row.items.clear();
        board_ = c;
        ++version_;
    }
    void retry(bool all) override {
        ++(all ? retried_all : retried);
        load_board();
    }
    void set_watched(const std::string& video, bool watched) override {
        auto d = std::make_shared<stremio::Details>(*details_);
        for (auto& v : d->videos)
            if (v.id == video) v.watched = watched;
        details_ = d;
        ++version_;
    }
    int retried = 0, retried_all = 0;
    void play_started(const std::string&) override {}
    void play_at(uint64_t, uint64_t, bool) override {}
    void play_ended(bool) override {}
    void stop_watching(const std::string& id) override { drop(board_, id); }
    void forget(const std::string& id) override { drop(history_, id); }
    std::shared_ptr<const stremio::Catalogs> history() const override { return history_; }

    // Unfinished titles in the first row, the same in the history.
    void watch(const std::vector<stremio::Item>& items, const char* type = stremio::kContinue) {
        auto b = std::make_shared<stremio::Catalogs>(*board_), h = std::make_shared<stremio::Catalogs>();
        stremio::Row row;
        row.progress = stremio::Progress::Ready;
        row.type = type;
        row.addon = "kept";  // when the others are filled
        row.items = items;
        if (!b->rows.empty() && b->rows[0].addon == "kept") b->rows[0] = row;
        else b->rows.insert(b->rows.begin(), row);
        row.type = "movie";
        h->rows = {row};
        board_ = b;
        history_ = h;
        ++version_;
    }
    // More of them have come.
    void answer(std::vector<stremio::Stream> streams, std::vector<std::string> failed = {}) {
        auto d = std::make_shared<stremio::Details>(*details_);
        d->poster = poster_, d->background = background_;
        d->streams = std::move(streams);
        d->streams_failed = std::move(failed);
        details_ = d;
        ++version_;
    }
    // To the titles of the first row, one each.
    void give_genres(const std::vector<std::string>& genres) {
        auto c = std::make_shared<stremio::Catalogs>(*board_);
        for (size_t i = 0; i < genres.size(); ++i) {
            auto& item = c->rows[0].items[i];
            item.type = "movie", item.genres = {genres[i]}, item.poster = "https://a/" + std::to_string(i);
        }
        board_ = c;
        ++version_;
    }
    void drop_first() {  // of the first screen
        auto c = std::make_shared<stremio::Catalogs>(*board_);
        c->rows.erase(c->rows.begin());
        board_ = c;
        ++version_;
    }
    void looking(bool still) {
        auto d = std::make_shared<stremio::Details>(*details_);
        d->streams_loading = still;
        details_ = d;
        ++version_;
    }
    // Three pages of forty.
    void discover(const stremio::Wish& wish) override {
        wishes.push_back(wish);
        auto d = std::make_shared<stremio::Discover>();
        d->types = {"movie", "series"}, d->type = wish.type.empty() ? "movie" : wish.type;
        d->genres = {"Crime", "Drama"}, d->genre = wish.genre, d->genre_asked = !wish.genre.empty() && wish.year.empty();
        d->years = {"2026", "1999"}, d->year = wish.year, d->year_asked = !wish.year.empty();
        d->lists = {{"a/top", "Popular", "Cinemeta"}, {"a/year", "New", "Cinemeta"}}, d->list = d->year_asked ? "a/year" : "a/top";
        d->others = {{"language", wish.others.count("language") ? wish.others.at("language") : "", {"Arabic", "French"}, false}};
        discover_ = d;
        discover_more();
    }
    void discover_more() override {
        auto d = std::make_shared<stremio::Discover>(*discover_);
        for (int n = 0; n < 40; ++n) {
            stremio::Item item;
            const int at = static_cast<int>(d->items.size());
            item.id = "d" + std::to_string(at), item.type = d->type, item.name = "Title " + std::to_string(at), item.year = at % 2 ? "2020-2024" : "1999", item.poster = "https://i/" + item.id;
            item.rating = at % 10 == 0 ? "" : std::to_string(at % 10) + ".4";
            item.genres = {at % 3 ? "Drama" : "Crime"};
            item.countries = {at % 4 ? "France" : "Egypt"};
            d->items.push_back(item);
        }
        d->progress = stremio::Progress::Ready;
        d->more = d->items.size() < 120;
        discover_ = d;
        ++version_, ++pages;
    }
    std::shared_ptr<const stremio::Discover> discovered() const override { return discover_; }
    std::vector<stremio::Wish> wishes;
    int pages = 0;
    std::shared_ptr<const stremio::Discover> discover_ = std::make_shared<stremio::Discover>();
    std::vector<std::string> genres_;
    std::string poster_, background_;
    uint64_t resume = 0;
    std::shared_ptr<const stremio::Catalogs> board() const override { return board_; }
    std::shared_ptr<const stremio::Catalogs> search_results() const override { return found_; }
    std::shared_ptr<const stremio::Details> details() const override { return details_; }
    std::shared_ptr<const stremio::AddonSubtitles> subtitles() const override { return nullptr; }
    std::shared_ptr<const stremio::Languages> languages() const override { return languages_; }
    void look_for_languages(const std::string& type, const std::string& video) override { languages_asked.push_back(type + " " + video); }
    void answer_languages(const std::string& json) {
        auto l = std::make_shared<stremio::Languages>();
        CHECK(stremio::parse(json, *l));
        languages_ = l, ++version_;
    }
    std::vector<std::string> languages_asked;
    std::shared_ptr<const stremio::Languages> languages_ = std::make_shared<stremio::Languages>();
    std::shared_ptr<const stremio::Addons> addons() const override { return addons_; }
    std::shared_ptr<const stremio::AddonPage> addon_page() const override { return page_; }
    void check_addon(const std::string& address) override {
        auto p = std::make_shared<stremio::AddonPage>();
        if (address == "bad") p->error = "no\nway";
        else {
            p->found = true;
            p->needs_configuration = address == "configure";
            p->addon = {"https://" + address + "/secret/manifest.json", "New " + address, "1.0.0", std::string(700, 'd'), {"stream", "x"}, false, true};
        }
        page_ = p;
        ++version_;
    }
    void close_addon() override { page_ = std::make_shared<stremio::AddonPage>(); ++version_; }
    void install_addon() override {
        auto p = std::make_shared<stremio::AddonPage>(*page_);
        auto a = std::make_shared<stremio::Addons>(*addons_);
        p->installed = true;
        a->installed.push_back(p->addon);
        page_ = p;
        addons_ = a;
        shift_rows();
    }
    void remove_addon(const std::string& url) override {
        auto a = std::make_shared<stremio::Addons>(*addons_);
        a->installed.erase(std::remove_if(a->installed.begin(), a->installed.end(), [&](const auto& x) { return x.url == url; }), a->installed.end());
        a->standard_missing = true;
        addons_ = a;
        shift_rows();
    }
    void restore_addons() override { addons_ = first_addons(); shift_rows(); }
    void save(bool saved) override {
        auto d = std::make_shared<stremio::Details>(*details_);
        d->saved = saved;
        details_ = d;
        ++version_;
    }
    void keep(const std::string& id, bool saved) override { kept_.push_back({id, saved}); }
    std::vector<std::pair<std::string, bool>> kept_;
    std::shared_ptr<const stremio::Catalogs> library() const override { return history_; }
    std::shared_ptr<const stremio::Account> account() const override { return account_; }
    void sign_in() override { set_account({"", 0, "AB" + std::to_string(++codes), "link.example", "https://a/", false, false, false, ""}); }
    void check_sign_in() override {
        if (++checks >= confirmed_after) set_account({"me***@example.com", 3, "", "", "", false, false, false, ""});
    }
    void cancel_sign_in() override {
        ++cancelled;
        if (account_->user.empty()) set_account({});
    }
    void sign_out() override { set_account({}); }
    bool torrents = false;
    void set_torrents(bool on) override { torrents = on; }
    void set_server(const std::string& address) override {
        auto s = std::make_shared<stremio::Server>();
        s->address = address;
        s->state = address.empty() ? stremio::Server::State::None : address[0] == '1' ? stremio::Server::State::Ready : stremio::Server::State::Failed;
        if (s->state == stremio::Server::State::Failed) s->error = "No answer. Is Stremio open on the computer, and allowed in its firewall?";
        server_ = s;
        ++version_;
    }
    std::shared_ptr<const stremio::Server> server() const override { return server_; }
    std::shared_ptr<const stremio::Server> server_ = std::make_shared<stremio::Server>();
    void sync() override { set_account({"me***@example.com", 3, "", "", "", false, false, true, "failed\nbefore"}); }
    void set_account(stremio::Account a) {
        account_ = std::make_shared<stremio::Account>(std::move(a));
        ++version_;
    }
    void lock_addons() {
        auto a = std::make_shared<stremio::Addons>(*addons_);
        a->locked = true;
        addons_ = a;
        ++version_;
    }
    int codes = 0, checks = 0, cancelled = 0, confirmed_after = 3;
    uint32_t version() const override { return version_; }

    std::vector<std::pair<int, int>> asked;

private:
    static std::shared_ptr<const stremio::Addons> first_addons() {
        auto a = std::make_shared<stremio::Addons>();
        a->installed = {{"https://c.d/manifest.json", "Needed", "1.0.0", "", {"catalog", "meta"}, true, false},
                        {"https://e.f/manifest.json", "Extra", "2.0.0", "a\nb", {"subtitles"}, false, false}};
        return a;
    }
    // Other rows come up, none of them loaded.
    void shift_rows() {
        fill(5, 0);
        auto c = std::make_shared<stremio::Catalogs>(*board_);
        for (auto& row : c->rows)
            if (row.type != stremio::kContinue) row.title += " " + std::to_string(version_);
        board_ = c;
        ++version_;
    }
    void fill(int rows, int ready) {
        auto c = std::make_shared<stremio::Catalogs>();
        for (int r = 0; r < rows; ++r) {
            stremio::Row row;
            row.index = r;
            row.title = "Row " + std::to_string(r);
            row.progress = r >= ready ? stremio::Progress::Waiting : r == 2 ? stremio::Progress::Failed : stremio::Progress::Ready;
            if (row.progress == stremio::Progress::Ready && r != 1)  // the second row is empty
                for (int i = 0; i < 20; ++i)
                    row.items.push_back({"id" + std::to_string(i), i % 3 == 0 ? "movie" : i % 3 == 1 ? "series" : "tv", "Name " + std::to_string(i), "2000", i % 2 ? "https://a/" : "", "", "", 0});
            c->rows.push_back(row);
        }
        if (!board_->rows.empty() && board_->rows[0].addon == "kept") c->rows.insert(c->rows.begin(), board_->rows[0]);
        board_ = c;
        ++version_;
    }
    void drop(std::shared_ptr<const stremio::Catalogs>& from, const std::string& id) {
        auto c = std::make_shared<stremio::Catalogs>(*from);
        if (c->rows.empty()) return;
        auto& items = c->rows[0].items;
        items.erase(std::remove_if(items.begin(), items.end(), [&](const auto& i) { return i.id == id; }), items.end());
        from = c;
        ++version_;
    }

    std::shared_ptr<const stremio::Catalogs> board_, found_, history_;
    std::shared_ptr<const stremio::Addons> addons_ = first_addons();
    std::shared_ptr<const stremio::Account> account_ = std::make_shared<stremio::Account>();
    std::shared_ptr<const stremio::AddonPage> page_ = std::make_shared<stremio::AddonPage>();
    std::shared_ptr<const stremio::Details> details_;
    uint32_t version_ = 1;
};

class FakeImages : public ui::Images {
public:
    std::shared_ptr<const ui::Image> get(const std::string& url, int w, int h) override {
        if (w > 1000) wide_ = url;
        if (url.empty() || w > 1000) return nullptr;
        auto i = std::make_shared<ui::Image>();
        i->width = w;
        i->height = h;
        i->pixels.assign(static_cast<size_t>(w) * h, 0xFF808080u);
        return i;
    }
    bool failed(const std::string& url, int, int) override { return !url.empty() && url == broken_; }
    std::string wide_, broken_;  // the last one wanted for the whole screen; one that cannot be had
};

void test_subtitle_menu(const ui::Font& font) {
    using app::Button;
    using Kind = app::SubtitleChoice::Kind;
    using Result = app::SubtitleMenu::Result;
    const auto file = [](const char* language, const std::string& n, const char* label = "x") {
        return app::SubtitleChoice{Kind::File, -1, "https://s/" + n, language, label};
    };
    const std::vector<app::SubtitleChoice> some{{Kind::Track, 0, "", "French", "In the film: Forced"},
                                                {Kind::Track, 2, "", "French", "In the film"}, file("Arabic", "a1")};
    CHECK(app::choice_for(some, "French") == &some[1] && !app::choice_for(some, "") && !app::choice_for(some, "Dutch"));

    app::SubtitleMenu menu;
    app::Settings settings;
    int delay = 0;
    const auto press = [&](std::initializer_list<Button> buttons) {
        Result r = Result::None;
        for (const Button b : buttons) r = menu.press(b, settings, delay);
        return r;
    };
    CHECK(press({Button::Cross}) == Result::None);  // closed
    menu.open({});
    CHECK(press({Button::Right, Button::Up, Button::Cross}) == Result::Chosen && menu.chosen().kind == Kind::Off);
    menu.set_choices(some, true);
    CHECK(press({Button::Down, Button::Cross}) == Result::Chosen && menu.chosen().url == "https://s/a1");
    CHECK(press({Button::Down, Button::Right, Button::Down, Button::Cross}) == Result::Chosen && menu.chosen().track == 2);
    // More arrive: the focus stays on the same one.
    auto more = some;
    for (int n = 0; n < 30; ++n) more.push_back(file(n % 2 ? "Arabic" : "Dutch", "m" + std::to_string(n)));
    more.insert(more.begin(), {Kind::Track, 5, "", "French", "new"});
    menu.set_choices(more, false);
    CHECK(press({Button::Cross}) == Result::Chosen && menu.chosen().track == 2);
    // The language in use comes first the next time.
    const auto chosen = menu.chosen();
    press({Button::Circle});
    CHECK(!menu.is_open());
    menu.open(chosen);
    CHECK(press({Button::Left, Button::Up, Button::Down, Button::Cross}) == Result::Chosen && menu.chosen().language == "French");
    CHECK(press({Button::R1, Button::R1, Button::L1}) == Result::Delay && delay == 250);
    for (int n = 0; n < 1000; ++n) menu.press(Button::L1, settings, delay);
    CHECK(delay == -app::SubtitleMenu::kMostDelay);
    CHECK(press({Button::Square}) == Result::Size && settings.subtitle_size == 115);
    for (int n = 0; n < 100; ++n) {
        menu.press(Button::Square, settings, delay);
        CHECK(settings.subtitle_size >= app::kSmallestSubtitles && settings.subtitle_size <= app::kLargestSubtitles);
    }

    // Draws inside its place only, whatever was pressed.
    std::vector<uint32_t> pixels(1920 * 1080);
    ui::Canvas c(pixels.data(), 1920, 1080, 1920);
    uint32_t random = 1;
    for (int n = 0; n < 3000; ++n) {
        random = random * 1103515245 + 12345;
        const int what = static_cast<int>(random >> 16) % 13;
        if (what < 10) menu.press(static_cast<Button>(what), settings, delay);
        else if (what == 10) menu.set_choices(n % 3 == 0 ? std::vector<app::SubtitleChoice>{} : n % 3 == 1 ? some : more, n % 2);
        else menu.open(menu.chosen());
        if (n % 50) continue;
        std::fill(pixels.begin(), pixels.end(), 7u);
        menu.draw(c, font, settings, delay);
        for (int y = 0; y < 1080; y += 3)
            for (int x = 0; x < 1920; ++x)
                CHECK(c.row(y)[x] == 7u || (x >= menu.kX && x < menu.kX + menu.kWidth && y >= menu.kY && y < menu.kY + menu.kHeight));
    }

    const std::string path = "settings-test.json";
    CHECK(app::save_settings(path, {"Arabic", 130, ""}));
    CHECK(app::load_settings(path).subtitles == "Arabic" && app::load_settings(path).subtitle_size == 130);
    for (const char* bad : {"", "[]", "{", "{\"subtitles\":3,\"subtitle_size\":\"x\"}"}) {
        CHECK(platform::write_file(path, bad));
        CHECK(app::load_settings(path).subtitles.empty() && app::load_settings(path).subtitle_size == 100);
    }
    CHECK(platform::write_file(path, "{\"subtitle_size\":99999999999}") && app::load_settings(path).subtitle_size == app::kLargestSubtitles);
    CHECK(app::load_settings(path).next_episode);
    app::Settings all;
    for (const char* odd : {"{\"quality\":2160}", "{\"quality\":\"720\"}", "{\"quality\":-1}"}) CHECK(platform::write_file(path, odd) && app::load_settings(path).quality == 0);
    all.sound_delay = -340, all.streams = stremio::StreamOrder::Smallest;
    CHECK(app::save_settings(path, all) && app::load_settings(path).sound_delay == -340 && app::load_settings(path).streams == all.streams);
    CHECK(platform::write_file(path, "{\"sound_delay\":-99999,\"streams\":\"x\"}") && app::load_settings(path).sound_delay == -2000 &&
          app::load_settings(path).streams == stremio::StreamOrder::Best);
    {
        app::Settings s;
        s.keep_sound("tt1", "English"), s.keep_sound("tt2", "Japanese"), s.keep_sound("tt1", "French"), s.keep_sound("", "English"), s.keep_sound("tt3", "");
        CHECK(s.sounds.size() == 2 && app::save_settings(path, s));
        const auto back = app::load_settings(path);
        CHECK(back.sounds == s.sounds && back.sound_of("tt1") == "French" && back.sound_of("tt2") == "Japanese" && back.sound_of("tt3").empty() && back.sound_of("").empty());
        for (int i = 0; i < 100; ++i) s.keep_sound("x" + std::to_string(i), "English");
        CHECK(s.sounds.size() == 100 && s.sound_of("tt2").empty() && s.sound_of("x0") == "English");
        CHECK(platform::write_file(path, "{\"sounds\":[1,[\"a\"],[\"b\",2],[\"c\",\"English\"],{}]}") && app::load_settings(path).sounds.size() == 1);
    }
    CHECK(app::save_settings(path, {"", 100, "", false}) && !app::load_settings(path).next_episode);
    {
        app::Settings chosen;
        CHECK(app::load_settings(path).language.empty());
        chosen.language = "ar";
        CHECK(app::save_settings(path, chosen) && app::load_settings(path).language == "ar");
        chosen.language = "xx";
        CHECK(app::save_settings(path, chosen) && app::load_settings(path).language.empty());
    }
    platform::remove_file(path);
    CHECK(!app::save_settings("", {}));

    stremio::AddonSubtitles got;
    CHECK(stremio::parse(R"({"url":"u","loading":true,"files":[{"language":"ara","url":"https://s","addon":"A","label":null},3]})", got));
    stremio::Addons addons;
    stremio::AddonPage page;
    CHECK(stremio::parse(R"({"installed":[{"url":"u","name":"n","offers":["stream",1],"protected":true}],"standard_missing":true})", addons));
    CHECK(addons.standard_missing && addons.installed.size() == 1 && addons.installed[0].offers.size() == 1 && addons.installed[0].is_protected);
    CHECK(stremio::parse(R"({"loading":false,"error":"e","addon":null})", page) && !page.found && page.error == "e");
    CHECK(stremio::parse(R"({"installed":true,"addon":{"name":"n","torrents":true}})", page) && page.found && page.installed && page.addon.torrents);
    stremio::Account account;
    CHECK(stremio::parse(R"({"user":null,"saved":2,"code":"AB","address":"x","picture":"https://p","asking":true,"signing_in":false,"syncing":true,"error":null})", account));
    CHECK(account.user.empty() && account.saved == 2 && account.code == "AB" && account.picture == "https://p" && account.asking && account.syncing);
    CHECK(network::is_private("https://link.stremio.com/api/v2/read?code=AB") && network::is_private("https://api.strem.io/api/x"));
    CHECK(!network::is_private("https://v3-cinemeta.strem.io/x") && !network::is_private("https://link.stremio.com.x/"));
    CHECK(got.url == "u" && got.loading && got.files.size() == 2 && got.files[0].addon == "A" && got.files[0].label.empty());
    CHECK(app::language_name("pt-BR") == "Portuguese" && app::language_name("x-y") == "x-y" && app::language_name("zht") != "zht");
}

void write_ppm(const std::string& path, ui::Canvas& c) {
    std::ofstream f(path, std::ios::binary);
    f << "P6 " << c.width() << " " << c.height() << " 255\n";
    for (int y = 0; y < c.height(); ++y)
        for (int x = 0; x < c.width(); ++x) {
            const uint32_t p = c.row(y)[x];
            const char rgb[3] = {static_cast<char>(p >> 16), static_cast<char>(p >> 8),
                                 static_cast<char>(p)};
            f.write(rgb, 3);
        }
}

void test_stage() {
    struct Pictures : ui::Images {
        std::shared_ptr<const ui::Image> get(const std::string& url, int w, int h) override {
            ++asked;
            if (url.empty() || url == "slow") return nullptr;
            auto i = std::make_shared<ui::Image>();
            i->width = w, i->height = h;
            i->pixels.assign(static_cast<size_t>(w) * h, url == "red" ? 0xFFFF0000u : 0xFF0000FFu);
            return i;
        }
        int asked = 0;
    } images;
    std::vector<uint32_t> pixels(1920 * 1080);
    ui::Canvas c(pixels.data(), 1920, 1080, 1920);
    app::Stage stage;
    uint64_t now = 5000000;
    const auto run = [&](const std::string& url, int ms, bool from_right = false) {
        int drawings = 0;
        for (int i = 0; i < ms; i += 16)
            if (stage.update(url, from_right, now += 16000)) stage.draw(c, images), ++drawings;
        return drawings;
    };
    const auto at = [&](int x) { return c.row(300)[x] & 0xFFFFFF; };
    stage.update("red", false, now);
    stage.draw(c, images);
    CHECK(at(1900) == ui::kBackground && images.asked == 0);
    run("red", 300);
    CHECK(images.asked == 0);  // it is only passed
    run("red", 1000);
    CHECK((at(1900) >> 16) > 150 && (at(1900) & 0xFF) < 40 && (at(10) >> 16) < 60 && images.asked == 1);
    CHECK(run("red", 3000) == 0);  // rests
    // Another one is left before it is ready, and the first is wanted again.
    run("blue", 420);
    run("red", 1000);
    CHECK((at(1900) >> 16) > 150 && run("red", 1000) == 0);
    run("blue", 1000);
    CHECK((at(1900) & 0xFF) > 150 && (at(1900) >> 16) < 40);
    // It does not come: no picture of another film stays.
    run("slow", 2000);
    CHECK(at(1900) == ui::kBackground);
    run("red", 1000);
    run("", 1000);
    CHECK(at(1900) == ui::kBackground);
    run("red", 1500, true);
    CHECK((at(10) >> 16) > 150 && (at(1900) >> 16) < 60);
    stage.release();
    CHECK(run("red", 1500, true) > 3 && (at(10) >> 16) > 150);
    stremio::Item item;
    item.poster = "https://images.metahub.space/poster/small/tt1/img";
    CHECK(stremio::wide_picture(item) == "https://images.metahub.space/background/medium/tt1/img");
    item.poster = "https://a/poster/small/tt1/img";
    CHECK(stremio::wide_picture(item).empty());
    item.background = "https://b/wide";
    CHECK(stremio::wide_picture(item) == "https://b/wide");
}

void test_shell(const ui::Font& font, const char* preview_dir) {
    using app::Button;
    using Kind = app::Shell::Action::Kind;
    std::vector<uint32_t> pixels(1920 * 1080);
    ui::Canvas c(pixels.data(), 1920, 1080, 1920);
    FakeImages images;
    uint64_t now = 0;
    const auto settle = [&](app::Shell& shell) {
        int frames = 0;
        while (shell.update(now += 16000)) CHECK(++frames < 300);  // it comes to rest
    };
    {
        FakeLibrary library;
        app::KeptSettings settings("");
        app::Shell shell(library, images, font, settings, "test");
        shell.start();
        settle(shell);
        CHECK(!library.asked.empty() && library.asked[0].first == 0);
        CHECK(!shell.update(now += 16000));  // nothing changes by itself
        // Left of the first title is the menu, but not for a button that is held.
        const auto wait_a_second = [&] { for (int i = 0; i < 70; ++i) shell.update(now += 16000); };
        shell.press(Button::Right);
        shell.press(Button::Left);
        shell.press(Button::Left);
        shell.press(Button::Triangle);
        CHECK(shell.take_action().kind == Kind::AskSearch);  // no menu
        wait_a_second();
        for (const Button b : {Button::Left, Button::Down, Button::Down, Button::Cross}) shell.press(b);
        CHECK(shell.take_action().kind == Kind::AskSearch);  // its third line
        shell.draw(c);
        wait_a_second();
        for (const Button b : {Button::Left, Button::Right, Button::Triangle}) shell.press(b);
        CHECK(shell.take_action().kind == Kind::AskSearch);  // closed again
        // First film: its stream is played.
        shell.press(Button::Cross);
        settle(shell);
        shell.draw(c);
        shell.press(Button::Cross);
        auto action = shell.take_action();
        CHECK(action.kind == Kind::Play && action.stream.url == "https://a/film.mp4");
        CHECK(shell.take_action().kind == Kind::None);
        // The list of sources is behind the second button.
        for (const Button b : {Button::Right, Button::Cross, Button::Down}) shell.press(b);
        shell.draw(c);
        shell.press(Button::Cross);  // a torrent
        CHECK(shell.take_action().kind == Kind::None);
        // The series next to it, second season, third episode.
        shell.press(Button::Circle);
        shell.press(Button::Circle);
        for (const Button b : {Button::Right, Button::Cross}) shell.press(b);
        settle(shell);
        for (const Button b : {Button::Right, Button::Down, Button::Down, Button::Cross}) shell.press(b);
        settle(shell);
        CHECK(library.details()->video == "v12");
        shell.press(Button::Cross);
        action = shell.take_action();
        CHECK(action.kind == Kind::Play && action.title.find("2x3") != std::string::npos);
        // Neither film nor series: the streams come without choosing an episode.
        for (const Button b : {Button::Circle, Button::Circle, Button::Right, Button::Cross}) shell.press(b);
        settle(shell);
        CHECK(library.details()->video == "id2");
        shell.press(Button::Circle);
        shell.press(Button::Triangle);
        CHECK(shell.take_action().kind == Kind::AskSearch);
        shell.search("nothing");
        settle(shell);
        shell.draw(c);
        shell.press(Button::Cross);
        for (const Button b : {Button::Options, Button::Up, Button::Cross}) shell.press(b);
        CHECK(shell.take_action().kind == Kind::None);  // asks first
        shell.draw(c);
        for (const Button b : {Button::Circle, Button::Options, Button::Up, Button::Cross}) shell.press(b);
        CHECK(shell.take_action().kind == Kind::None);
        shell.press(Button::Cross);
        CHECK(shell.take_action().kind == Kind::Exit);
    }
    {
        // The network is away: the rows are asked for again, by the user and by themselves.
        FakeLibrary library;
        app::KeptSettings settings("");
        app::Shell shell(library, images, font, settings, "test");
        shell.start();
        settle(shell);
        const auto wait = [&](uint64_t seconds) {
            for (uint64_t i = 0; i < seconds * 4; ++i) shell.update(now += 250000);
        };
        library.lose("HTTP 404");
        wait(600);
        CHECK(library.retried == 0);  // that does not pass by itself
        shell.press(Button::Cross);
        CHECK(library.retried == 1 && library.retried_all == 0);
        library.lose("no answer");
        wait(15);
        CHECK(library.retried == 1);
        shell.draw(c);
        wait(10);
        CHECK(library.retried == 2);
        library.lose("no answer");
        wait(30);
        CHECK(library.retried == 2);
        for (const Button b : {Button::Options, Button::Down, Button::Down, Button::Down, Button::Down, Button::Down, Button::Down, Button::Down, Button::Cross}) shell.press(b);
        wait(600);
        CHECK(library.retried == 2);  // another screen
        shell.press(Button::Circle);
        CHECK(library.retried == 2);
        wait(5);
        CHECK(library.retried == 3);
    }
    {
        // Whether there are subtitles is known before the film is played.
        FakeLibrary library;
        app::KeptSettings settings("");
        app::Shell shell(library, images, font, settings, "test");
        shell.start();
        settle(shell);
        shell.press(Button::Cross);
        settle(shell);
        CHECK(library.languages_asked.empty());  // no language is wanted
        settings.now.subtitles = "Arabic";
        settle(shell);
        shell.update(now += 16000);
        CHECK(library.languages_asked == std::vector<std::string>{"movie id0"});
        bool good = true;
        const auto says = [&](const std::string& rest, const char* text) {
            library.answer_languages("{\"video\":\"id0\"," + rest + "}");
            settle(shell);
            shell.draw(c);
            return shell.about_subtitles(good).find(text) == 0;
        };
        CHECK(shell.about_subtitles(good).empty());  // of another film
        CHECK(says("\"waiting\":1,\"found\":{}", "Looking") && !good);
        CHECK(says("\"waiting\":1,\"found\":{\"ara\":2,\"ar\":1,\"eng\":4}", "Subtitles in Arabic: 3") && good);
        CHECK(says("\"waiting\":0,\"failed\":true,\"found\":{\"eng\":4}", "Not known") && !good);
        CHECK(says("\"waiting\":0,\"found\":{\"eng\":4}", "No Arabic subtitles. Short"));
        settings.keep_translation_key("K-1");
        CHECK(says("\"waiting\":0,\"found\":{\"eng\":4}", "No Arabic subtitles. A machine"));
        settings.now.translate = false;
        CHECK(says("\"waiting\":0,\"found\":{\"eng\":4}", "No subtitles in Arabic. There are"));
        CHECK(says("\"waiting\":0,\"found\":{\"fre\":4,\"x\":\"y\"}", "No subtitles in Arabic were"));
        CHECK(library.languages_asked.size() == 1);
    }
    {
        // Sources are asked for before they are needed: of an unfinished title where somebody stops,
        FakeLibrary library;
        app::KeptSettings settings("");
        app::Shell shell(library, images, font, settings, "test");
        shell.start();
        settle(shell);
        std::vector<stremio::Item> items(2);
        items[0].id = "a", items[0].type = "movie", items[1].id = "b", items[1].type = "series", items[1].video = "b:1:2";
        const auto wait = [&](int ms) { for (int i = 0; i < ms; i += 16) shell.update(now += 16000); };
        wait(2000);
        CHECK(library.ahead_.empty());  // other rows are only looked through
        library.watch(items);
        wait(300);
        CHECK(library.ahead_.empty());
        shell.press(Button::Up);
        shell.press(Button::Right);
        wait(600);
        shell.press(Button::Left);
        wait(300);
        CHECK(library.ahead_.empty());  // passed too quickly
        wait(1000);
        CHECK(library.ahead_ == std::vector<std::string>{"movie a "});
        shell.press(Button::Right);
        wait(3000);
        shell.press(Button::Left);
        wait(3000);
        CHECK(library.ahead_.size() == 2 && library.ahead_[1] == "series b b:1:2");  // "a" not again
    }
    {
        // and of the next episode, near the end of this one.
        FakeLibrary library;
        app::KeptSettings settings("");
        app::Shell shell(library, images, font, settings, "test");
        shell.start();
        settle(shell);
        shell.playing_at(99000, 100000);  // nothing is open
        for (const Button b : {Button::Right, Button::Cross}) shell.press(b);
        settle(shell);
        shell.press(Button::Cross);
        settle(shell);
        shell.press(Button::Cross);
        CHECK(shell.take_action().kind == Kind::Play && library.ahead_.empty());
        const std::string video = library.details()->video;
        constexpr uint64_t kMinute = 60000;
        shell.playing_at(0, 0);
        shell.playing_at(30 * kMinute, 40 * kMinute);
        shell.playing_at(2 * kMinute, 5 * kMinute);  // less than half of a short one
        CHECK(library.ahead_.empty());
        shell.playing_at(38 * kMinute, 40 * kMinute);
        shell.playing_at(39 * kMinute, 40 * kMinute);
        CHECK(library.ahead_.size() == 1 && library.ahead_[0].find("series ") == 0);
        const std::string asked = library.ahead_[0].substr(library.ahead_[0].rfind(' ') + 1);
        CHECK(asked != video);
        shell.finished();
        settle(shell);
        CHECK(library.details()->video == asked);  // the one that is opened then
    }
    {
        // Seen episodes, and the one to go on with.
        FakeLibrary library;
        library.seen = {"v0", "v9", "v10"};
        app::KeptSettings settings("");
        app::Shell shell(library, images, font, settings, "test");
        shell.start();
        settle(shell);
        for (const Button b : {Button::Right, Button::Cross}) shell.press(b);
        settle(shell);
        shell.draw(c);
        shell.press(Button::Square);
        settle(shell);
        shell.draw(c);
        CHECK(library.details()->videos[11].watched);
        shell.press(Button::Square);
        settle(shell);
        CHECK(!library.details()->videos[11].watched);
        shell.press(Button::Cross);
        settle(shell);
        CHECK(library.details()->video == "v11");
        // An add-on that did not answer is asked again, by opening the page anew.
        const int before = library.opened;
        shell.press(Button::R1);
        CHECK(library.opened == before + 1 && library.closed == 1 && library.asked_all == 1);
        for (int i = 0; i < 5; ++i) shell.press(Button::R1, true);  // still down
        CHECK(library.opened == before + 1 && library.asked_all == 1);
        settle(shell);
        CHECK(library.details()->video == "v11");
        shell.press(Button::Cross);
        CHECK(shell.take_action().title.find("2x2") != std::string::npos);
        library.answer({}, {"Other"});
        settle(shell);
        shell.draw(c);
        shell.press(Button::Cross);
        CHECK(library.opened == before + 2 && shell.take_action().kind == Kind::None);
    }
    {
        // Unfinished titles: a film, and a series at its second episode.
        FakeLibrary library;
        library.resume = 3725000;
        app::KeptSettings settings("");
        app::Shell shell(library, images, font, settings, "test");
        shell.start();
        library.watch({{"film", "movie", "Film", "", "", "39 min left", "", 56}, {"show", "series", "Show", "", "", "2x3, next", "v12", 0}});
        settle(shell);
        shell.draw(c);
        CHECK((c.row(490 + 209 - 10)[152 + 50] & 0xFFFFFF) == ui::kAccent);
        shell.press(Button::Cross);
        settle(shell);
        shell.draw(c);
        // Goes on where it was left, with the stream of last time; or starts again.
        shell.press(Button::Cross);
        auto action = shell.take_action();
        CHECK(action.kind == Kind::Play && action.start_ms == 3725000 && action.stream.url == "https://a/second.mp4");
        shell.press(Button::Square);
        action = shell.take_action();
        CHECK(action.kind == Kind::Play && action.start_ms == 0);
        for (const Button b : {Button::Right, Button::Right, Button::Cross, Button::Down, Button::Cross}) shell.press(b);  // that of last time is the first
        CHECK(shell.take_action().stream.url == "https://a/film.mp4");
        // The series opens at its episode; Circle leads to the list of episodes, there.
        for (const Button b : {Button::Circle, Button::Circle, Button::Right, Button::Cross}) shell.press(b);
        settle(shell);
        CHECK(library.details()->video == "v12");
        shell.press(Button::Cross);
        CHECK(shell.take_action().title.find("2x3") != std::string::npos);
        for (const Button b : {Button::Circle, Button::Down, Button::Cross}) shell.press(b);
        CHECK(library.details()->video == "v13");
        // Seen to its end: the next one, but nothing after the last season, only specials.
        shell.finished();
        settle(shell);
        CHECK(library.details()->video == "v14");
        for (int n = 0; n < 20; ++n) {
            shell.finished();
            settle(shell);
        }
        CHECK(library.details()->video == "v19");
        shell.press(Button::Cross);
        CHECK(shell.take_action().title.find("2x10") != std::string::npos);
        for (const Button b : {Button::Circle, Button::Circle}) shell.press(b);
        shell.finished();  // not on a title: nothing
        // It was played last and comes first now: the focus stays on it.
        library.watch({{"show", "series", "Show", "", "", "", "v13", 0}, {"film", "movie", "Film", "", "", "", "", 56}});
        settle(shell);
        shell.press(Button::Square);
        settle(shell);
        CHECK(library.board()->rows[0].items.size() == 1 && library.board()->rows[0].items[0].id == "film");
        shell.press(Button::Square);
        settle(shell);
        CHECK(library.board()->rows[0].items.empty());
        shell.press(Button::Square);  // an ordinary row
        CHECK(shell.take_action().kind == Kind::None);
        // The history, from the menu.
        for (const Button b : {Button::Options, Button::Down, Button::Down, Button::Down, Button::Down, Button::Cross}) shell.press(b);
        settle(shell);
        shell.draw(c);
        for (const Button b : {Button::Square, Button::Square, Button::Square}) {
            shell.press(b);
            settle(shell);
        }
        CHECK(library.history()->rows[0].items.empty());
        shell.draw(c);
        shell.press(Button::Circle);
        CHECK(!library.asked.empty());
    }
    {
        // Add-ons and settings.
        FakeLibrary library;
        platform::remove_file("shell-settings.json");  // of a run that failed
        app::KeptSettings settings("shell-settings.json");
        app::Shell shell(library, images, font, settings, "test");
        shell.start();
        settle(shell);
        const auto press = [&](std::initializer_list<Button> buttons) {
            for (const Button b : buttons) shell.press(b);
            settle(shell);
            shell.draw(c);
        };
        press({Button::Options, Button::Down, Button::Down, Button::Down, Button::Down, Button::Down, Button::Cross, Button::Cross});
        CHECK(shell.take_action().kind == Kind::AskAddress);
        press({Button::Down, Button::Cross});
        CHECK(shell.take_action().kind == Kind::ReadAddress);
        press({Button::Down, Button::Square, Button::Square});  // the one that is needed
        CHECK(library.addons()->installed.size() == 2);
        press({Button::Down, Button::Square, Button::Up, Button::Down, Button::Square});  // not twice in a row
        CHECK(library.addons()->installed.size() == 2);
        library.asked.clear();
        press({Button::Square});
        CHECK(library.addons()->installed.size() == 1);
        press({Button::Down, Button::Down, Button::Down, Button::Cross});  // put back
        CHECK(library.addons()->installed.size() == 2);
        for (const char* what : {" \n", "bad", "configure"}) {
            shell.check_addon(what);
            settle(shell);
            press({Button::Cross, Button::Cross, Button::Circle});
        }
        CHECK(library.addons()->installed.size() == 2);
        shell.check_addon("good");
        settle(shell);
        press({Button::Cross});
        CHECK(library.addons()->installed.size() == 3);
        press({Button::Cross});  // back in the list, not once more
        CHECK(library.addons()->installed.size() == 3);
        // The home screen has other rows now, and asks for them.
        shell.take_action();
        press({Button::Circle});
        CHECK(!library.asked.empty());
        CHECK(library.board()->rows[0].progress != stremio::Progress::Waiting);

        press({Button::Options, Button::Down, Button::Down, Button::Down, Button::Down, Button::Down, Button::Down, Button::Down, Button::Cross});
        press({Button::L1, Button::R1, Button::R1, Button::R1, Button::R1, Button::Right});  // the last page
        CHECK(settings.now.language == "ar" && ui::arabic());
        press({Button::Left});  // the next one is on the left now
        CHECK(settings.now.language == "en" && !ui::arabic());
        press({Button::Right});
        CHECK(settings.now.language.empty() && !ui::arabic());
        // Also from the list beside; Circle leaves it as it was.
        press({Button::Cross, Button::Down, Button::Circle});
        CHECK(settings.now.language.empty());
        press({Button::Cross, Button::Down, Button::Down, Button::Down, Button::Cross});
        CHECK(settings.now.language == "en");
        press({Button::Cross, Button::Down, Button::Up, Button::Up, Button::Up, Button::Cross, Button::L1, Button::L1, Button::L1});
        CHECK(settings.now.language.empty());
        press({Button::Right, Button::Down, Button::Left, Button::Down, Button::Right, Button::Down, Button::Cross, Button::Down, Button::Cross});
        CHECK(!settings.now.subtitles.empty() && settings.now.subtitle_size == 85 && settings.now.subtitle_yellow && settings.now.subtitle_box);
        for (int n = 0; n < 20; ++n) press({Button::Up});
        press({Button::Down});
        for (int n = 0; n < 20; ++n) press({Button::Right});
        CHECK(settings.now.subtitle_size == app::kLargestSubtitles);
        press({Button::R1, Button::Left, Button::Down, Button::Left});
        CHECK(settings.now.sound > settings.now.subtitles && settings.now.sound_delay == -20);
        {   // A slider is written once it rests, whatever is shown by then.
            constexpr uint64_t kLater = 1ull << 40;
            shell.update(kLater);
            CHECK(app::load_settings("shell-settings.json").sound_delay == -20);
            shell.press(Button::Left);
            shell.update(kLater);
            shell.press(Button::Left);
            shell.update(kLater + 400 * 1000);  // held: the time begins anew
            shell.update(kLater + 900 * 1000);
            CHECK(settings.now.sound_delay == -60 && app::load_settings("shell-settings.json").sound_delay == -20);
            shell.update(kLater + 1000 * 1000);
            CHECK(app::load_settings("shell-settings.json").sound_delay == -60);
            shell.press(Button::Right), shell.press(Button::Right);
            shell.update(kLater + 1100 * 1000);
            shell.update(kLater + 1800 * 1000);
            const app::Settings kept = app::load_settings("shell-settings.json");
            CHECK(kept.sound == settings.now.sound && kept.subtitle_yellow && kept.subtitle_box && kept.sound_delay == -20);
        }
        press({Button::Up, Button::Right});
        CHECK(settings.now.sound.empty());
        // Everything back, but only when asked twice. What was typed stays.
        settings.now.server = "192.168.1.9";
        press({Button::R1, Button::Cross, Button::Down, Button::Down, Button::Cross});
        CHECK(settings.now.quality == 720 && app::load_settings("shell-settings.json").quality == 720);
        press({Button::Right});
        CHECK(settings.now.quality == 480);
        press({Button::R1, Button::Down, Button::Down, Button::Cross, Button::Up, Button::Down, Button::Cross});
        CHECK(!settings.now.subtitles.empty());
        press({Button::Cross});
        CHECK(settings.now.quality == 0 && settings.now.subtitles.empty() && settings.now.subtitle_size == 100 && !settings.now.subtitle_box && settings.now.server == "192.168.1.9");
        for (int n = 0; n < 5; ++n) press({Button::Down, Button::Cross, Button::Right, Button::Square, Button::Triangle});  // the version
        CHECK(shell.take_action().kind == Kind::None);
        // Every page in both languages.
        for (const char* language : {"ar", "en"}) {
            settings.now.subtitles = *language == 'a' ? "Arabic" : "", settings.now.server.clear();
            settings.now.subtitle_size = 130, settings.now.subtitle_box = *language == 'a', settings.now.subtitle_yellow = true;
            ui::set_language(language);
            for (int n = 0; n < 5; ++n) press({Button::L1, Button::R1, Button::R1, Button::L1, Button::L1});
            for (int n = 0; n < 5; ++n) press({*language == 'a' ? Button::R1 : Button::L1});
            for (int page = 0; page < 4; ++page) {
                const auto picture = [&](int at) {
                    settle(shell);
                    for (int i = 0; i < 60; ++i) shell.update(now += 16000);
                    shell.draw(c);
                    if (preview_dir) write_ppm(std::string(preview_dir) + "/settings-" + language + std::to_string(page) + std::to_string(at) + ".ppm", c);
                };
                picture(0);
                press({Button::Down, Button::Down});
                picture(2);
                press({Button::Up, Button::Up, Button::Cross});
                picture(3);
                press({Button::Circle, *language == 'a' ? Button::L1 : Button::R1});
                if (page == 2) press({Button::Options, Button::Options});
            }
        }
        ui::set_language("");
        platform::remove_file("shell-settings.json");
    }
    {
        // The best picture first; who has chosen one keeps it when others come before it.
        FakeLibrary library;
        app::KeptSettings settings("");
        app::Shell shell(library, images, font, settings, "test");
        shell.start();
        settle(shell);
        shell.press(Button::Cross);
        settle(shell);
        const auto stream = [](const char* name, const char* url, int height, uint64_t size) {
            stremio::Stream s{"Add-on", name, "Open film", url, *url ? "" : "torrent, needs a streaming server", {}, false, ""};
            s.height = height, s.size = size;
            return s;
        };
        std::vector<stremio::Stream> streams{stream("Torrent", "", 1080, 0), stream("4K", "https://a/4k", 2160, 9100000000), stream("Watch", "https://a/w", 0, 0),
                                             stream("720p", "https://a/720", 720, 850000000), stream("1080p", "https://a/1080", 1080, 2300000000)};
        streams[0].description = "Film.1080p \U0001F464 726 \U0001F4BE 838.35 MB \u2699\uFE0F Nyaa\nMulti Subs / \U0001F1EC\U0001F1E7 / \U0001F1EB\U0001F1F7";
        streams[4].format = "HEVC", streams[4].sharing = 120, streams[4].torrent = true;
        library.answer(streams);
        settle(shell);
        shell.draw(c);
        if (preview_dir) write_ppm(std::string(preview_dir) + "/streams.ppm", c);
        if (preview_dir) {
            library.answer({streams[0], streams[0]}, {"Comet", "Easynews", "Jackett Community", "Stream Cinema"});
            settle(shell);
            shell.draw(c);
            write_ppm(std::string(preview_dir) + "/none.ppm", c);
            library.answer(streams);
            settle(shell);
        }
        {
            // It does not start: the next best one, then none.
            shell.press(Button::Cross);
            auto play = shell.take_action();
            CHECK(play.stream.url == "https://a/1080" && play.others && play.by_itself && !play.again);
            shell.play_another(725000, true);
            play = shell.take_action();
            CHECK(play.stream.url == "https://a/720" && !play.others && play.start_ms == 725000 && play.again);
            {   // Picked by the user in the middle of the film, from what came meanwhile as well.
                auto more = streams;
                more.push_back(stream("Late", "https://a/late", 1080, 0));
                more.push_back(stream("Odd", "https://a/odd", 1080, 0));
                more.back().codec = "AV1";
                library.answer(more);
                auto all = shell.sources();
                CHECK(all.size() == 4);  // no 4K, no AV1, nothing without an address
                const auto place = [&](const char* url) { return std::find_if(all.begin(), all.end(), [&](const auto& s) { return s.url == url; }); };
                CHECK(place("https://a/late") != all.end() && place("https://a/late")->suggested && !place("https://a/720")->suggested && !place("https://a/w")->facts.empty());
                CHECK(std::count_if(all.begin(), all.end(), [](const auto& s) { return s.suggested; }) == 1);
                shell.play_source("https://a/late", 1234567);
                play = shell.take_action();
                CHECK(play.kind == app::Shell::Action::Kind::Play && play.stream.url == "https://a/late" && play.start_ms == 1234567 && !play.by_itself && !play.again);
                shell.play_source("https://a/1080", 99);  // back to one that was left before
                play = shell.take_action();
                CHECK(play.stream.url == "https://a/1080" && play.start_ms == 99);
                shell.play_source("https://a/gone", 5);
                CHECK(shell.take_action().kind == app::Shell::Action::Kind::None);
                shell.play_source("https://a/720", 7);
                CHECK(shell.take_action().start_ms == 7);
                library.answer(streams);
                settle(shell);
            }
            shell.play_another();
            CHECK(shell.take_action().kind == app::Shell::Action::Kind::None);
            shell.press(Button::Circle);
            settle(shell);
            shell.press(Button::Cross);
            library.answer(streams);
            settle(shell);
        }
        {
            // Too slow: it says so, and is not recommended when the page is opened again.
            app::Shell other(library, images, font, settings, "test");
            other.start();
            settle(other);
            other.press(Button::Cross);
            library.answer(streams);
            settle(other);
            {
                // The film behind its page, or its poster.
                library.poster_ = "https://i/poster", library.background_ = "https://i/wide";
                std::vector<uint32_t> page(1920 * 1080);
                ui::Canvas c(page.data(), 1920, 1080, 1920);
                const auto wide = [&] { return library.answer(streams), settle(other), images.wide_.clear(), other.draw(c), images.wide_; };
                CHECK(wide() == "https://i/wide");
                images.broken_ = "https://i/wide";
                CHECK(wide() == "https://i/poster");
                library.background_.clear();
                CHECK(wide() == "https://i/poster");
                images.broken_.clear();
                library.poster_.clear();
                library.answer(streams);
                settle(other);
            }
            other.press(Button::Cross);
            CHECK(other.take_action().stream.url == "https://a/1080");
            app::Outcome slow;
            slow.started = slow.gave_up = true;
            slow.speed_mbit = 1.5;
            other.played(slow);
            other.play_another(725000, true);
            CHECK(other.take_action().start_ms == 725000);
            other.press(Button::Circle);
            other.press(Button::Cross);
            library.answer(streams);
            settle(other);
            for (const Button b : {Button::Right, Button::Cross}) other.press(b);
            other.draw(c);
            if (preview_dir) write_ppm(std::string(preview_dir) + "/tested.ppm", c);
            other.press(Button::Cross);
            CHECK(other.take_action().stream.url == "https://a/720");
        }
        for (const int wish : {720, 480, 1080}) {
            FakeLibrary same;
            app::KeptSettings wished("");
            wished.now.quality = wish;
            app::Shell other(same, images, font, wished, "test");
            other.start();
            settle(other);
            other.press(Button::Cross);
            settle(other);
            auto some = streams;
            if (wish == 1080) some[4].size = 40000000000 / 4;  // 11 Mbit/s in two hours
            same.answer(some);
            settle(other);
            for (const char* language : {"en", "ar"}) {
                ui::set_language(language);
                other.draw(c);
                if (preview_dir) write_ppm(std::string(preview_dir) + "/wish-" + language + std::to_string(wish) + ".ppm", c);
            }
            ui::set_language("");
            other.press(Button::Cross);
            CHECK(other.take_action().stream.url == "https://a/720" || wish == 1080);
        }
        for (const Button b : {Button::Right, Button::Cross, Button::Down}) shell.press(b);  // the 720p one
        streams.push_back(stream("1080p, large", "https://b/1080", 1080, 5000000000));
        library.answer(streams);
        settle(shell);
        shell.press(Button::Cross);
        const auto picked = shell.take_action();
        CHECK(picked.stream.url == "https://a/720" && picked.others && !picked.by_itself);  // the user chose it
        settings.now.streams = stremio::StreamOrder::AsListed;
        streams.push_back(stream("New", "https://b/new", 0, 0));
        library.answer(streams);
        settle(shell);
        shell.press(Button::Up);
        shell.press(Button::Cross);
        CHECK(shell.take_action().stream.url == "https://a/w");
    }
    {
        // What was played is remembered without its name, and says what else could be liked.
        const std::string file = "taste-test.json";
        platform::remove_file(file);
        stremio::Details film;
        film.id = "tt1", film.name = "A Secret Name", film.genres = {"Crime", "Drama"}, film.description = "Words " + std::string(400, 'x') + " end", film.background = "https://b/1", film.year = "1999";
        {
            app::Taste taste(file);
            taste.played(film);
            film.id = "tt2", film.genres = {"Comedy"};
            taste.played(film);
        }
        std::string text;
        CHECK(platform::read_file(file, text) && text.find("Secret") == std::string::npos);
        app::Taste taste(file);
        const auto item = [](const char* id, std::vector<std::string> genres) {
            stremio::Item i;
            i.id = id, i.type = "movie", i.poster = "https://i/p", i.genres = std::move(genres);
            return i;
        };
        auto one = item("tt1", {});
        one.year = "2001";
        taste.describe(one);
        CHECK(one.genres.size() == 2 && one.background == "https://b/1" && one.description == "Words..." && one.year == "2001");
        taste.forget("tt1");
        auto gone = item("tt1", {});
        taste.describe(gone);
        CHECK(gone.genres.empty());
        taste.clear();
        CHECK(!platform::read_file(file, text));
        CHECK(platform::write_file(file, "[1,{\"id\":3},{\"id\":\"a\",\"genres\":[4,\"Drama\"]}]"));
        auto a = item("a", {});
        app::Taste(file).describe(a);
        CHECK(a.genres == std::vector<std::string>{"Drama"});
        platform::remove_file(file);

        stremio::Catalogs lists;
        lists.rows.resize(2);
        lists.rows[0].items = {item("x", {"Drama"}), item("tt1", {"Crime", "Drama"}), item("y", {"Crime", "Drama"}), item("z", {"War", "Sport"})};
        lists.rows[1].items = {item("y", {"Crime", "Drama"}), item("w", {"Drama", "War"})};
        const auto found = app::Taste::suggest({one, item("n", {"Drama"})}, lists, 9);
        CHECK(found.genres.size() == 2 && found.genres[0] == "Drama");
        CHECK(found.items.size() == 3 && found.items[0].id == "y" && found.items[1].id == "x" && found.items[2].id == "w");  // "z" has nothing in common
        CHECK(app::Taste::suggest({}, lists, 9).items.empty());
    }
    {
        // The row of suggestions, under the unfinished titles. The motion ends, and can be off.
        for (const bool motion : {true, false}) {
            FakeLibrary library;
            app::KeptSettings settings("");
            settings.now.motion = motion;
            app::Shell shell(library, images, font, settings, "test");
            shell.set_taste(std::make_unique<app::Taste>(""));
            shell.start();
            settle(shell);
            shell.draw(c);
            std::vector<stremio::Item> items(3);
            for (int i = 0; i < 3; ++i) items[static_cast<size_t>(i)].id = "u" + std::to_string(i), items[static_cast<size_t>(i)].type = "movie", items[static_cast<size_t>(i)].name = "Unfinished", items[static_cast<size_t>(i)].progress = 40;
            library.watch(items);
            settle(shell);
            shell.draw(c);
            shell.press(Button::Right);
            shell.update(now += 16000);
            shell.draw(c);
            // The frame is on its way only when there is motion.
            const bool there = (c.row(490 + 100)[152 + 398 + 372 + 12] & 0xFFFFFF) == ui::kAccent;
            CHECK(there == !motion);
            settle(shell);
            shell.draw(c);
            CHECK((c.row(490 + 100)[152 + 398 + 372 + 12] & 0xFFFFFF) == ui::kAccent);
            // The last setting is on the screen.
            for (const Button b : {Button::Options, Button::Down, Button::Down, Button::Down, Button::Down, Button::Down, Button::Down, Button::Down, Button::Cross, Button::R1, Button::R1, Button::R1, Button::Down}) shell.press(b);
            settle(shell);
            shell.draw(c);
            for (int i = 0; i < 60; ++i) shell.update(now += 16000);  // the frame gets there
            shell.draw(c);
            CHECK((c.row(224 + 96 + 40)[96 + 2] & 0xFFFFFF) == ui::kAccent);
            shell.press(Button::Right);
            CHECK(settings.now.motion != motion);
        }
    }
    {
        // Titles like this one, of the lists that are there: most in common first.
        FakeLibrary library;
        library.genres_ = {"Crime", "Drama", "Mystery"};
        app::KeptSettings settings("");
        app::Shell shell(library, images, font, settings, "test");
        shell.start();
        std::vector<stremio::Item> items;
        const auto add = [&](const char* id, const char* type, std::vector<std::string> genres, const char* poster = "https://i/p") {
            stremio::Item item;
            item.id = id, item.type = type, item.name = id, item.poster = poster, item.genres = std::move(genres);
            items.push_back(item);
        };
        add("this", "movie", {"Crime", "Drama", "Mystery"});
        add("two", "movie", {"Drama", "Crime"});
        add("one", "movie", {"Drama"});
        add("show", "series", {"Crime", "Drama"});
        add("all", "movie", {"Mystery", "Crime", "Drama"});
        add("all", "movie", {"Mystery", "Crime", "Drama"});
        add("bare", "movie", {"Mystery", "Crime"}, "");
        stremio::Catalogs lists;
        lists.rows.resize(1);
        lists.rows[0].items = items;
        stremio::Details to;
        to.id = "this", to.type = "movie", to.genres = library.genres_;
        const auto found = stremio::similar_titles(to, lists, 9);
        CHECK(found.size() == 2 && found[0].id == "all" && found[1].id == "two");
        CHECK(stremio::similar_titles(to, lists, 1).size() == 1);
        library.watch(items, "movie");  // an unfinished title would not be suggested
        settle(shell);
        shell.press(Button::Cross);
        settle(shell);
        shell.draw(c);
        // To one of them and on to another, and back the same way.
        for (const Button b : {Button::Down, Button::Right, Button::Right, Button::Cross}) shell.press(b);
        settle(shell);
        shell.draw(c);
        CHECK(library.details()->id == "two");
        for (const Button b : {Button::Down, Button::Cross}) shell.press(b);
        settle(shell);
        CHECK(library.details()->id == "this");
        for (const char* id : {"two", "this"}) {
            shell.press(Button::Circle);
            settle(shell);
            CHECK(library.details()->id == id);
        }
        // The play button takes the recommended one, also after a look at the list.
        for (const Button b : {Button::Right, Button::Cross, Button::Circle, Button::Left, Button::Cross}) shell.press(b);
        CHECK(shell.take_action().stream.url == "https://a/film.mp4");
        // And out of the page.
        shell.press(Button::Circle);
        const int closed = library.closed;
        shell.press(Button::Circle);  // on the lists already
        CHECK(library.closed == closed);
    }
    {
        // Looking through the lists.
        FakeLibrary library;
        app::KeptSettings settings("");
        app::Shell shell(library, images, font, settings, "test");
        shell.start();
        settle(shell);
        const auto press = [&](std::initializer_list<Button> buttons) {
            for (const Button b : buttons) {
                for (int i = 0; i < 40; ++i) shell.update(now += 16000);  // nobody holds it
                shell.press(b);
                settle(shell);
                shell.draw(c);
            }
        };
        press({Button::Options, Button::Down, Button::Cross});
        CHECK(library.wishes.size() == 1 && library.pages == 1);
        // More when the end comes near, up to the last page.
        press({Button::Down, Button::Down, Button::Down, Button::Down});
        CHECK(library.pages == 2);
        for (int i = 0; i < 20; ++i) press({Button::Down});
        CHECK(library.pages == 3);
        press({Button::Cross});
        CHECK(library.details()->id == "d119");
        press({Button::Circle, Button::Circle});  // back to the same place, then to the filters
        CHECK(library.wishes.size() == 1);
        // The add-on knows genres and years, but not both at once: Crime is sorted out here.
        press({Button::Right, Button::Right, Button::Cross, Button::Down, Button::Cross});
        CHECK(library.wishes.size() == 2 && library.wishes.back().genre == "Crime" && library.wishes.back().year.empty());
        press({Button::Up, Button::Right, Button::Cross, Button::Down, Button::Down, Button::Cross});
        CHECK(library.wishes.size() == 3 && library.wishes.back().genre == "Crime" && library.wishes.back().year == "1999");
        // Without the year it is not the list of years any more; and all of it at once.
        press({Button::Cross, Button::L1, Button::Cross});
        CHECK(library.wishes.size() == 4 && library.wishes.back().list.empty() && library.wishes.back().year.empty());
        press({Button::Square});
        CHECK(library.wishes.size() == 5 && library.wishes.back().genre.empty());
        press({Button::Triangle});
        CHECK(shell.take_action().kind == Kind::AskSearch);
        press({Button::Circle, Button::Circle});

        // The same without a screen: what the titles say, and what the add-on has done.
        app::Browse browse;
        browse.take(library.discovered());
        const auto filter = [&](app::By by) {
            for (const auto& f : browse.filters())
                if (f.by == by) return f;
            return app::Filter{};
        };
        CHECK(filter(app::By::List).shown[1] == "New\nCinemeta" && filter(app::By::Other).name == "language");
        const auto pick = [&](app::By by, const std::string& value) {
            const auto f = filter(by);
            const auto at = std::find(f.values.begin(), f.values.end(), value);
            CHECK(at != f.values.end());
            return browse.choose(f, static_cast<int>(at - f.values.begin()));
        };
        const size_t all = browse.items().size();
        CHECK(all == 40 && !browse.narrowed());
        CHECK(!pick(app::By::Rating, "7") && browse.items().size() == 12);  // .7, .8 and .9 of ten
        CHECK(!pick(app::By::Country, "Egypt") && browse.items().size() < 12 && browse.looked() == 40 && browse.narrowed());
        for (const auto* item : browse.items()) CHECK(item->countries[0] == "Egypt" && item->rating[0] >= '7');
        CHECK(!browse.clear() && browse.items().size() == all && !browse.narrowed());
        CHECK(pick(app::By::Other, "Arabic") && browse.wish().others.at("language") == "Arabic" && browse.items().empty());
        CHECK(browse.progress() == stremio::Progress::Loading);

        // What was found: every title once, filters only for what the titles say.
        auto found = std::make_shared<stremio::Catalogs>();
        found->rows.resize(3);
        const auto add = [&](size_t row, const char* id, const char* type, const char* year) {
            stremio::Item item;
            item.id = id, item.type = type, item.year = year;
            found->rows[row].progress = stremio::Progress::Ready;
            found->rows[row].items.push_back(item);
        };
        add(0, "a", "movie", "1999"), add(0, "b", "movie", "2020"), add(1, "a", "movie", "1999"), add(1, "s", "series", "2020\u20132027");
        found->rows[2].progress = stremio::Progress::Failed;
        app::Browse search;
        search.take(found);
        CHECK(search.items().size() == 3 && search.filters().size() == 2 && search.progress() == stremio::Progress::Ready);
        CHECK(search.filters()[1].by == app::By::Year && search.filters()[1].values == std::vector<std::string>({"", "2020", "1999"}));
        CHECK(!search.choose(search.filters()[1], 1) && search.items().size() == 2);
        CHECK(!search.choose(search.filters()[0], 2) && search.items().size() == 1 && search.items()[0]->id == "s");
        search.take(found);  // more has come: the choice stays
        CHECK(search.items().size() == 1);
        stremio::Discover read;
        CHECK(stremio::parse(R"({"types":["movie"],"type":"movie","lists":[{"key":"a/b","title":"T","addon":"A"}],"genre_asked":true,"progress":"failed","error":"X","more":true,"others":[{"name":"n","options":["1"],"value":"1","required":true}],"items":[{"id":"i","countries":["Egypt"]}]})", read));
        CHECK(read.genre_asked && !read.year_asked && read.more && read.progress == stremio::Progress::Failed && read.others[0].required && read.items[0].countries[0] == "Egypt");
    }
    {
        // Films from USB.
        FakeLibrary library;
        app::KeptSettings settings("");
        app::Shell shell(library, images, font, settings, "test");
        shell.start();
        settle(shell);
        const std::string root = "shell-films";
        platform::make_folder(root);
        platform::make_folder(root + "/Series");
        for (const char* name : {"/Film 1.mkv", "/Film 2.mkv", "/\u0641\u064A\u0644\u0645 3.mp4"}) platform::write_file(root + name, std::string(3000000, 'x'));
        const auto open = [&] { for (const Button b : {Button::Options, Button::Down, Button::Down, Button::Down, Button::Down, Button::Down, Button::Down, Button::Down, Button::Down, Button::Cross}) shell.press(b); };
        open();
        shell.draw(c);
        shell.press(Button::Cross);
        shell.press(Button::Circle);
        shell.set_films(std::make_unique<app::Films>(std::vector<app::Films::Root>{{root, "USB disk 1"}}, ""));
        open();
        for (const Button b : {Button::Cross, Button::Down, Button::Cross}) shell.press(b);
        auto play = shell.take_action();
        CHECK(play.kind == app::Shell::Action::Kind::Play && play.stream.local && play.title == "Film 1.mkv" && play.start_ms == 0 && !play.others);
        shell.film_at(root + "/Film 1.mkv", 700000, 5400000, true);
        shell.draw(c);
        if (preview_dir) write_ppm(std::string(preview_dir) + "/films.ppm", c);
        shell.press(Button::Cross);
        CHECK(shell.take_action().start_ms == 700000);
        shell.press(Button::Square);
        CHECK(shell.take_action().start_ms == 0);
        shell.finished();
        shell.press(Button::Cross);
        CHECK(shell.take_action().title == "Film 2.mkv");
        for (const Button b : {Button::Circle, Button::Circle}) shell.press(b);
        std::filesystem::remove_all(root);
        open();
        shell.draw(c);
        if (preview_dir) write_ppm(std::string(preview_dir) + "/no-films.ppm", c);
        shell.press(Button::Cross);
        CHECK(shell.take_action().kind == app::Shell::Action::Kind::None);
    }
    {
        // The streaming server.
        FakeLibrary library;
        app::KeptSettings settings("server-settings.json");
        app::Shell shell(library, images, font, settings, "test");
        shell.start();
        settle(shell);
        for (const Button b : {Button::Options, Button::Down, Button::Down, Button::Down, Button::Down, Button::Down, Button::Down, Button::Down, Button::Cross}) shell.press(b);
        for (const Button b : {Button::R1, Button::R1, Button::Down, Button::Down, Button::Down}) shell.press(b);
        CHECK(!settings.now.torrents);
        shell.press(Button::Cross);
        CHECK(library.torrents && app::load_settings("server-settings.json").torrents);
        settle(shell);
        shell.draw(c);
        if (preview_dir) write_ppm(std::string(preview_dir) + "/torrents.ppm", c);
        // The key for the translation, two pages before.
        for (const Button b : {Button::L1, Button::L1, Button::Down, Button::Down, Button::Down, Button::Down, Button::Triangle}) shell.press(b);
        CHECK(shell.take_action().kind == app::Shell::Action::Kind::AskKey && settings.now.translate);
        shell.set_translation_key("K-1");
        CHECK(settings.translation_key() == "K-1");
        ui::set_language("ar");
        shell.draw(c);
        if (preview_dir) write_ppm(std::string(preview_dir) + "/key.ppm", c);
        ui::set_language("");
        shell.press(Button::Square);
        shell.press(Button::Left);
        CHECK(settings.translation_key().empty() && !settings.now.translate);
        for (const Button b : {Button::R1, Button::R1, Button::Down, Button::Down, Button::Down, Button::Down, Button::Cross}) shell.press(b);
        CHECK(shell.take_action().kind == Kind::AskServer);
        for (const char* address : {"x", " 192.168.1.5 "}) {
            shell.set_server(address);
            settle(shell);
            shell.draw(c);
            if (preview_dir) write_ppm(std::string(preview_dir) + (*address == 'x' ? "/server-bad.ppm" : "/server.ppm"), c);
        }
        CHECK(library.server()->address == "192.168.1.5" && app::load_settings("server-settings.json").server == "192.168.1.5");
        shell.press(Button::Square);
        CHECK(settings.now.server.empty() && library.server()->state == stremio::Server::State::None);
        platform::remove_file("server-settings.json");
    }
    {
        // The next episode plays by itself.
        FakeLibrary library;
        app::KeptSettings settings("");
        app::Shell shell(library, images, font, settings, "test");
        shell.start();
        settle(shell);
        const auto wait = [&](int seconds) {
            for (int i = 0; i < seconds * 10; ++i) shell.update(now += 100000);
            shell.draw(c);
        };
        library.watch({{"show", "series", "Show", "", "", "", "v12", 40}});
        settle(shell);
        for (const Button b : {Button::Up, Button::Up, Button::Up, Button::Cross}) shell.press(b);
        settle(shell);
        shell.press(Button::Cross);
        CHECK(shell.take_action().kind == Kind::Play);
        for (const char* next : {"v13", "v14", "v15", "v16"}) {
            shell.finished();
            wait(9);
            CHECK(shell.take_action().kind == Kind::None && library.details()->video == next);
            wait(2);
            const auto action = shell.take_action();
            CHECK(action.kind == Kind::Play && !action.stream.url.empty());
        }
        // Nobody has pressed anything for long.
        shell.finished();
        wait(30);
        CHECK(shell.take_action().kind == Kind::None);
        shell.press(Button::Cross);
        CHECK(shell.take_action().kind == Kind::Play);
        // Circle stops it, and does not leave the page.
        shell.finished();
        wait(3);
        shell.press(Button::Circle);
        wait(30);
        CHECK(shell.take_action().kind == Kind::None);
        shell.press(Button::Cross);
        CHECK(shell.take_action().title.find("2x9") != std::string::npos);
        settings.now.next_episode = false;
        shell.finished();
        wait(30);
        CHECK(shell.take_action().kind == Kind::None && library.details()->video == "v19");
    }
    {
        // The library, and the account.
        FakeLibrary library;
        app::KeptSettings settings("");
        app::Shell shell(library, images, font, settings, "test");
        shell.start();
        settle(shell);
        const auto press = [&](std::initializer_list<Button> buttons) {
            for (const Button b : buttons) shell.press(b);
            settle(shell);
            shell.draw(c);
        };
        const auto pass = [&](int seconds) {
            for (int i = 0; i < seconds; ++i) shell.update(now += 1000000);
            shell.draw(c);
        };
        press({Button::Cross});
        press({Button::Triangle});
        CHECK(library.details()->saved);
        press({Button::Triangle, Button::Down, Button::Triangle});  // not twice in a row
        CHECK(library.details()->saved);
        press({Button::Triangle});
        CHECK(!library.details()->saved);
        stremio::Item kept{"k1", "movie", "Kept", "", "", "", "", 0, true}, seen = kept;
        seen.id = "k2";
        seen.saved = false;
        library.watch({kept, seen});
        press({Button::Options, Button::Down, Button::Down, Button::Down, Button::Cross, Button::Square});
        CHECK(library.library()->rows[0].items.size() == 2);
        press({Button::Options, Button::Down, Button::Cross, Button::Square, Button::Right, Button::Square});  // the menu opens where one is
        CHECK(library.library()->rows[0].items.size() == 1 && library.library()->rows[0].items[0].id == "k1");
        press({Button::Square, Button::Square});
        CHECK(library.library()->rows[0].items.empty());

        press({Button::Options, Button::Down, Button::Down, Button::Cross});
        CHECK(library.codes == 0);
        press({Button::Cross});
        CHECK(library.codes == 1);
        library.confirmed_after = 1000;
        pass(590);
        CHECK(library.checks > 100 && library.checks < 150 && !library.account()->code.empty());
        pass(20);  // too old
        const int checks = library.checks;
        CHECK(library.account()->code.empty() && library.cancelled == 1);
        pass(20);
        CHECK(library.checks == checks);
        press({Button::Cross, Button::Circle});
        CHECK(library.account()->code.empty() && library.cancelled == 2);  // left before it was confirmed
        press({Button::Options, Button::Down, Button::Down, Button::Down, Button::Down, Button::Down, Button::Down, Button::Cross, Button::Cross});
        library.confirmed_after = library.checks + 2;
        pass(12);
        CHECK(!library.account()->user.empty());
        press({Button::Cross});
        CHECK(library.account()->syncing);
        press({Button::Square, Button::Cross, Button::Square});
        CHECK(!library.account()->user.empty());

        // Without the list of the account nothing may be changed.
        library.lock_addons();
        settle(shell);
        press({Button::Options, Button::Up, Button::Cross, Button::Down, Button::Down, Button::Down, Button::Square, Button::Square});
        CHECK(library.addons()->installed.size() == 2);
        shell.check_addon("good");
        settle(shell);
        press({Button::Cross});
        CHECK(library.addons()->installed.size() == 2);
        press({Button::Options, Button::Down, Button::Cross, Button::Square, Button::Square});
        CHECK(library.account()->user.empty());
    }
    {
        // The library is a page of titles with what narrows them. What was played comes
        // first there, and the focus stays on its title.
        FakeLibrary library;
        app::KeptSettings settings("");
        app::Shell shell(library, images, font, settings, "test");
        shell.start();
        const auto press = [&](std::initializer_list<Button> buttons) {
            for (const Button b : buttons) shell.press(b), settle(shell);
        };
        std::vector<stremio::Item> kept(20);
        for (size_t i = 0; i < kept.size(); ++i) kept[i].id = "k" + std::to_string(i), kept[i].type = i < 12 ? "movie" : "series", kept[i].name = "Kept", kept[i].saved = true;
        library.watch(kept);
        press({Button::Options, Button::Down, Button::Down, Button::Down, Button::Cross, Button::Down, Button::Right});
        std::rotate(kept.begin(), kept.begin() + 15, kept.end());
        library.watch(kept);
        settle(shell);
        press({Button::Cross});
        CHECK(library.details()->id == "k8");
        // Only the series; then all of them again.
        press({Button::Circle, Button::Circle, Button::Cross, Button::Down, Button::Down, Button::Cross, Button::Down, Button::Cross});
        CHECK(library.details()->type == "series");
        press({Button::Circle, Button::Up, Button::Square, Button::Down});
        for (const Button b : {Button::R1, Button::R1}) press({b});
        press({Button::Cross});
        CHECK(library.details()->id == "k14");

        // On the first screen Circle goes back to the start, then to the top, then to the menu.
        press({Button::Circle, Button::Up, Button::Up, Button::Up, Button::Circle, Button::Down, Button::Right, Button::Right, Button::Circle, Button::Cross});
        const std::string second = library.details()->id;
        press({Button::Circle, Button::Circle, Button::Cross});
        CHECK(library.details()->id == "k15" && second != "k15");
        press({Button::Circle, Button::Circle, Button::Down, Button::Down, Button::Down, Button::Cross, Button::Options, Button::Cross});  // the library, and there once more
        press({Button::Cross});
        CHECK(library.details()->id == "k14" || library.details()->id == "k15");
    }
    {
        // "Play" before there are sources: it is done once one has come.
        FakeLibrary library;
        app::KeptSettings settings("");
        app::Shell shell(library, images, font, settings, "test");
        shell.start();
        settle(shell);
        const auto streams = [&] { return library.details()->streams; };
        const auto looking = [&](bool still, std::vector<stremio::Stream> found) {
            library.looking(still);
            library.answer(std::move(found));
        };
        shell.press(Button::Cross);
        settle(shell);
        const auto found = streams();
        CHECK(!found.empty());
        looking(true, {});
        settle(shell);
        shell.press(Button::Cross);
        settle(shell);
        CHECK(shell.take_action().kind == Kind::None);
        looking(false, found);
        settle(shell);
        CHECK(shell.take_action().kind == Kind::Play);
        // A better one may still come, for a moment.
        looking(true, {});
        settle(shell);
        shell.press(Button::Cross);
        looking(true, found);
        shell.update(now += 16000);
        CHECK(shell.take_action().kind == Kind::None);
        shell.update(now += 2600000);
        CHECK(shell.take_action().kind == Kind::Play);
        // Any button, or nothing found: then it does not.
        looking(true, {});
        settle(shell);
        for (const Button b : {Button::Cross, Button::Right}) shell.press(b);
        looking(false, found);
        settle(shell);
        CHECK(shell.take_action().kind == Kind::None);
        looking(true, {});
        settle(shell);
        for (const Button b : {Button::Left, Button::Cross}) shell.press(b);
        looking(false, {});
        settle(shell);
        looking(false, found);
        settle(shell);
        CHECK(shell.take_action().kind == Kind::None);
    }
    {
        // What was searched for: the last one first, without writing it again.
        FakeLibrary library;
        platform::remove_file("searches.json");
        app::KeptSettings settings("searches.json");
        app::Shell shell(library, images, font, settings, "test");
        shell.start();
        settle(shell);
        const auto asks = [&] { return shell.take_action().kind == Kind::AskSearch; };
        const auto press = [&](std::initializer_list<Button> buttons) {
            for (const Button b : buttons) shell.press(b), settle(shell), shell.draw(c);
        };
        press({Button::Triangle});
        CHECK(asks());  // there is nothing to choose from
        for (const char* query : {"one", "two", "one"}) shell.search(query), settle(shell);
        CHECK((settings.now.searches == std::vector<std::string>{"one", "two"}) && app::load_settings("searches.json").searches == settings.now.searches);
        press({Button::Triangle});
        CHECK(!asks());
        press({Button::Cross});
        CHECK(asks());
        press({Button::Triangle, Button::Triangle});
        CHECK(asks());
        press({Button::Triangle, Button::Down, Button::Down, Button::Down, Button::Cross});
        CHECK(!asks() && settings.now.searches[0] == "two" && library.search_results()->query == "two");
        press({Button::Triangle, Button::Square, Button::Down, Button::Square, Button::Circle});
        CHECK(settings.now.searches == std::vector<std::string>{"one"});
        press({Button::Triangle, Button::Down, Button::Square, Button::Triangle});
        CHECK(asks() && settings.now.searches.empty() && app::load_settings("searches.json").searches.empty());
        for (int i = 0; i < 30; ++i) settings.now.keep_search("n" + std::to_string(i));
        CHECK(settings.now.searches.size() == 10 && settings.now.searches[0] == "n29");
        platform::remove_file("searches.json");
    }
    {
        // Square puts a title into the library from any list. Kinds of films lead to Discover.
        FakeLibrary library;
        app::KeptSettings settings("");
        app::Shell shell(library, images, font, settings, "test");
        shell.set_taste(std::make_unique<app::Taste>(""));
        shell.start();
        settle(shell);
        const auto press = [&](std::initializer_list<Button> buttons) {
            for (const Button b : buttons) shell.press(b), settle(shell), shell.draw(c);
        };
        library.load_board_rows(0, 0);
        library.give_genres({"Drama", "Crime", "Horror", "Action", "Unheard of"});
        settle(shell);
        press({Button::Right, Button::Square});
        CHECK(library.kept_.size() == 1 && library.kept_[0].first == "id1" && library.kept_[0].second);
        stremio::Item item;
        item.id = "id1", item.type = "movie", item.name = "Kept", item.saved = true;
        library.watch({item}, "movie");
        library.drop_first();
        settle(shell);
        press({Button::Square});
        CHECK(library.kept_.size() == 1);  // that has to be sure
        press({Button::Square});
        CHECK(library.kept_.size() == 2 && !library.kept_[1].second);
        // The kinds in their own order: Action, Drama, Crime, Horror.
        press({Button::Circle, Button::Down, Button::Square, Button::Right, Button::Cross});
        CHECK(library.kept_.size() == 2 && !library.wishes.empty() && library.wishes.back().genre == "Drama" && library.wishes.back().type == "movie");
        press({Button::Circle, Button::Circle});
    }
    // Any buttons in any order, with content changing in between.
    std::mt19937 random(5);
    FakeLibrary library;
    app::KeptSettings settings("");
        app::Shell shell(library, images, font, settings, "test");
    shell.start();
    for (int i = 0; i < 6000; ++i) {
        shell.press(static_cast<Button>(random() % 11));
        if (random() % 4 == 0) shell.update(now += random() % 100000);
        if (random() % 200 == 0) library.load_board();
        if (random() % 100 == 0) shell.check_addon(random() % 2 ? "bad" : "good");
        if (random() % 150 == 0) library.watch({{"film", "movie", "Film", "", "", "", "", 56}, {"show", "series", "S", "", "", "", "v" + std::to_string(random() % 30), 0}});
        if (random() % 100 == 0) shell.search(random() % 2 ? "nothing" : "some");
        if (random() % 60 == 0) shell.draw(c);
        shell.take_action();
    }
}


// Sound at other speeds.
void test_stretch() {
    using player::Stretch;
    CHECK(player::next_speed(100, 1) == 125 && player::next_speed(100, -1) == 75 && player::next_speed(200, 1) == 200 && player::next_speed(50, -1) == 50);
    CHECK(app::speed_text(100) == "1x" && app::speed_text(75) == "0.75x" && app::speed_text(150) == "1.5x" && app::speed_text(50) == "0.5x");
    constexpr double kPi = 3.14159265358979;
    std::vector<int16_t> in(48000 * 2 * 12);
    for (size_t i = 0; i < in.size() / 2; ++i) {
        in[i * 2] = static_cast<int16_t>(9000 * std::sin(2 * kPi * 440 * static_cast<double>(i) / 48000));
        in[i * 2 + 1] = static_cast<int16_t>(5000 * std::sin(2 * kPi * 440 * static_cast<double>(i) / 48000));
    }
    const auto stretch = std::make_unique<Stretch>();
    size_t used = 0;
    double film = 0;  // where the last step began
    const auto play = [&](int percent, int steps) {
        std::vector<int16_t> out(static_cast<size_t>(steps) * Stretch::kStep * 2);
        for (int s = 0; s < steps; ++s) {
            // In two portions, as from a ring.
            const size_t n = stretch->missing(percent), first = n / 3;
            CHECK((used + n) * 2 <= in.size());
            stretch->add(&in[used * 2], first);
            stretch->add(&in[(used + first) * 2], n - first);
            used += n;
            film = static_cast<double>(used) - stretch->behind();
            stretch->step(percent, &out[static_cast<size_t>(s) * Stretch::kStep * 2]);
        }
        return out;
    };
    // Unchanged at the usual speed.
    CHECK(play(100, 50) == std::vector<int16_t>(in.begin(), in.begin() + 50 * Stretch::kStep * 2) && film == 49.0 * Stretch::kStep);
    for (const int percent : {150, 50, 200, 75, 125, 175}) {
        const double before = film;
        const auto out = play(percent, 47);
        CHECK(std::fabs(film - before - 47.0 * Stretch::kStep * percent / 100) < 1100);
        // The pitch stays: 440 waves in a second. No jumps: a wave of this height changes by 518 at most.
        int waves = 0, most = 0;
        for (size_t i = 2; i < out.size(); i += 2) {
            waves += out[i - 2] < 0 && out[i] >= 0;
            most = std::max(most, std::abs(out[i] - out[i - 2]));
        }
        CHECK(std::abs(waves - 440 * 47 * Stretch::kStep / 48000) <= 3);
        CHECK(most < 640);
        // Back to the usual speed and the sound goes on at once, exactly.
        const auto plain = play(100, 3);
        const auto at = static_cast<size_t>(film) - 2 * Stretch::kStep;
        CHECK(std::memcmp(&plain[Stretch::kStep * 2], &in[(at + Stretch::kStep) * 2], Stretch::kStep * 8) == 0);
    }
    stretch->reset();
    CHECK(stretch->missing(100) == Stretch::kStep);
    stretch->add(nullptr, stretch->missing(200));
    std::vector<int16_t> out(Stretch::kStep * 2, 7);
    stretch->step(200, out.data());
    CHECK(std::all_of(out.begin(), out.end(), [](int16_t v) { return v == 0; }));
}

void test_sound_menu(const ui::Font& font, const char* preview_dir) {
    using app::Button;
    using Result = app::SoundMenu::Result;
    app::SoundMenu menu;
    int delay = 0;
    CHECK(menu.press(Button::Right, delay) == Result::None && delay == 0);  // closed
    menu.open({{"English", true}, {"Odd", false}, {"French", true}}, 0);
    CHECK(menu.press(Button::Cross, delay) == Result::None);  // heard already
    menu.press(Button::Down, delay);
    CHECK(menu.press(Button::Cross, delay) == Result::None && menu.chosen() == 0);  // cannot be heard
    menu.press(Button::Down, delay);
    CHECK(menu.press(Button::Cross, delay) == Result::Chosen && menu.chosen() == 2);
    CHECK(menu.press(Button::Right, delay) == Result::Delay && delay == 20 && menu.press(Button::L1, delay) == Result::Delay && delay == -180);
    for (int n = 0; n < 20; ++n) menu.press(Button::L1, delay);
    CHECK(delay == -2000 && menu.press(Button::Left, delay) == Result::None);
    using Places = std::vector<std::string>;
    CHECK(app::made_in({}) == "" && app::made_in({"Nowhere"}) == "" && app::made_in({"Canada", "United States"}) == "English" && app::made_in({"France", "Belgium"}) == "French");
    CHECK(app::made_in({"United States", "Japan"}) == "English" && app::made_in(Places{"Japan", "United States"}) == "" && app::made_in(Places{"Austria", "Germany"}) == "German");
    {
        // Every row once, whoever does it, and as often as it is asked for.
        platform::Crew crew;
        for (int round = 0; round < 2000; ++round) {
            const int rows = round % 1100;
            std::vector<uint8_t> done(static_cast<size_t>(rows));
            crew.share(rows, [&](int from, int to) {
                for (int y = from; y < to; ++y) ++done[static_cast<size_t>(y)];
            });
            CHECK(std::all_of(done.begin(), done.end(), [](uint8_t n) { return n == 1; }));
        }
    }
    {   // The one to begin with.
        const auto track = [](const char* language, bool supported = true) { player::Track t; t.language = language; t.supported = supported; return t; };
        const std::vector<player::Track> tracks{track("jpn"), track("fre", false), track("eng"), track("fra"), track("eng")};
        CHECK(app::sound_in(tracks, "", 0) == 0 && app::sound_in(tracks, "English", 0) == 2 && app::sound_in(tracks, "English", 4) == 4);
        CHECK(app::sound_in(tracks, "French", 0) == 3 && app::sound_in(tracks, "German", 0) == 0 && app::sound_in(tracks, "German", -1) == -1);
        CHECK(app::sound_in({}, "English", -1) == -1 && app::sound_in(tracks, "English", 9) == 2);
        CHECK(app::sound_in(tracks, "German", app::sound_in(tracks, "French", 0)) == 3);  // a wish it cannot fulfil, then the setting
    }
    CHECK(app::delay_text(-180) == "-0.18 s" && app::delay_text(1020) == "+1.02 s" && app::delay_text(0) == "0 s");
    std::vector<uint32_t> pixels(1920 * 1080, 7u);
    ui::Canvas c(pixels.data(), 1920, 1080, 1920);
    menu.draw(c, font, delay);
    if (preview_dir) write_ppm(std::string(preview_dir) + "/sound.ppm", c);
    using Place = app::SubtitleMenu;
    for (int y = 0; y < 1080; ++y)
        for (int x = 0; x < 1920; ++x)
            CHECK(c.row(y)[x] == 7u || (x >= Place::kX && x < Place::kX + Place::kWidth && y >= Place::kY && y < Place::kY + Place::kHeight));
    menu.press(Button::Square, delay);
    CHECK(!menu.is_open());
    menu.open({}, -1);  // a film without sound
    menu.press(Button::Up, delay), menu.press(Button::Cross, delay);
    menu.draw(c, font, delay);
    CHECK(menu.chosen() == -1);
}

void test_chapters() {
    using app::Chapters;
    const auto chapter = [](int from_s, int to_s, const char* title) { return player::Chapter{from_s * 1000000ll, to_s * 1000000ll, title}; };
    const std::string none;
    CHECK(Chapters().empty() && Chapters().next(5) == -1 && Chapters().previous(5) == -1 && Chapters().name_at(5).empty() && Chapters().skip_at(5).what == none);
    CHECK(Chapters({chapter(0, 1400, "Film")}, 1400000).empty());  // the whole
    const Chapters c({chapter(120, 210, "Opening"), chapter(0, 120, "Part A"), chapter(210, 1200, ""), chapter(1200, 1290, "[ED]"), chapter(1290, 1400, "Preview\n2")}, 1400000);
    CHECK(c.marks() == (std::vector<uint64_t>{120000, 210000, 1200000, 1290000}));
    CHECK(c.name_at(0) == "1/5: Part A" && c.name_at(120000) == "2/5: Opening" && c.name_at(500000) == "3/5" && c.name_at(1399000) == "5/5: Preview 2");
    CHECK(c.next(0) == 120000 && c.next(120000) == 210000 && c.next(1300000) == -1);
    CHECK(c.previous(130000) == 120000 && c.previous(121000) == 0 && c.previous(50000) == 0 && c.previous(0) == 0);
    CHECK(c.skip_at(119999).what == none && c.skip_at(120000).what == std::string("Skip the opening") && c.skip_at(120000).to_ms == 210000 && c.skip_at(130000).from_ms == 120000);
    CHECK(c.skip_at(207000).what == none && c.skip_at(210000).what == none && c.skip_at(1200000).what == std::string("Skip the credits") && c.skip_at(1300000).what == none);
    // By the whole name only, and only what can be one.
    const auto offers = [&](const char* name, int seconds) { return Chapters({chapter(0, 60, "A"), chapter(60, 60 + seconds, name), chapter(60 + seconds, 1400, "B")}, 1400000).skip_at(61000).what != none; };
    for (const char* name : {"OP", "Intro", "Opening 1", "- opening credits -", "Recap", "End Credits", "G\u00e9n\u00e9rique", "\u0627\u0644\u0645\u0642\u062f\u0645\u0629"}) CHECK(offers(name, 90));
    for (const char* name : {"Chapter 2", "Introduction", "The Opening of the Door", "Operation", "Education", "", "12"}) CHECK(!offers(name, 90));
    CHECK(!offers("Intro", 5) && !offers("Intro", 900));
    // Files with nonsense in them.
    const Chapters odd({chapter(-5, 10, "x"), chapter(0, 0, "y"), chapter(600, 500, "z"), chapter(9000, 9100, "after the end"), chapter(300, 900, "over the next")}, 1400000);
    CHECK(odd.marks() == (std::vector<uint64_t>{300000, 600000}) && odd.name_at(10) == "1/3: y" && odd.next(700000) == -1);
    std::vector<player::Chapter> many;
    for (int i = 0; i < 5000; ++i) many.push_back(chapter(i * 2, i * 2 + 2, "n"));
    CHECK(Chapters(many, 0).marks().size() == 299);
    const Chapters late({player::Chapter{21000, 4021000, "A"}, player::Chapter{4021000, 60021000, "B"}}, 60000);
    CHECK(late.marks() == std::vector<uint64_t>{4021} && late.name_at(0) == "1/2: A");
    // The credits are the last: to the end.
    CHECK(Chapters({chapter(0, 1300, "A"), chapter(1300, 0, "Credits")}, 1400000).skip_at(1310000).to_ms == 1400000);
}

void test_source_menu(const ui::Font& font, const char* preview_dir) {
    using app::Button;
    app::SourceMenu menu;
    CHECK(!menu.press(Button::Cross) && !menu.is_open());
    std::vector<app::SourceChoice> all;
    for (int i = 0; i < 20; ++i) {
        const std::string n = std::to_string(i);
        all.push_back({"u" + n, "Film.2020.1080p.WEB.x264-GROUP " + n, "Add-on, torrent", "1080p, H.264, about 5.1 Mbit/s, 4.2 GB", i % 4 ? "" : "Too slow here, 3.1 Mbit/s", false, i == 4});
    }
    menu.open(all, "u2", false);
    CHECK(menu.is_open() && menu.chosen() == "u2");
    CHECK(!menu.press(Button::Cross) && !menu.is_open());  // it goes on
    menu.open(all, "u2", true);  // it does badly
    CHECK(menu.chosen() == "u4" && menu.press(Button::Cross) && !menu.is_open() && menu.chosen() == "u4");
    menu.open(all, "u2", false);
    menu.press(Button::Up), menu.press(Button::Up), menu.press(Button::Up);
    CHECK(menu.chosen() == "u19");
    menu.press(Button::Down), menu.press(Button::R1);
    CHECK(menu.chosen() == "u6");
    menu.press(Button::L1), menu.press(Button::L1);
    CHECK(menu.chosen() == "u0");
    for (int n = 0; n < 9; ++n) menu.press(Button::R1);
    CHECK(menu.chosen() == "u19" && !menu.press(Button::Circle) && !menu.is_open());
    std::vector<uint32_t> pixels(1920 * 1080, 7u);
    ui::Canvas c(pixels.data(), 1920, 1080, 1920);
    for (const char* language : {"en", "ar"}) {
        ui::set_language(language);
        menu.open(all, "u2", true);
        menu.draw(c, font);
        if (preview_dir) write_ppm(std::string(preview_dir) + "/sources-" + language + ".ppm", c);
    }
    ui::set_language("");
    using Place = app::SubtitleMenu;
    for (int y = 0; y < 1080; ++y)
        for (int x = 0; x < 1920; ++x)
            CHECK(c.row(y)[x] == 7u || (x >= Place::kX && x < Place::kX + Place::kWidth && y >= Place::kY && y < Place::kY + Place::kHeight));
    menu.open({}, "u2", true);
    menu.press(Button::Up), menu.press(Button::Down), menu.press(Button::L1), menu.press(Button::R1);
    CHECK(!menu.press(Button::Cross) && menu.is_open());
    menu.draw(c, font);
}

void test_screens(const char* preview_dir) {
    ui::Font font;
    CHECK(!font.load({}));
    const auto data = read(std::string(SOURCE_DIR) + "/assets/fonts/Gontserrat-Regular.ttf");
    CHECK(font.load(data));
    ui::Font wide;
    const auto wide_data = read(std::string(SOURCE_DIR) + "/assets/fonts/DejaVuSans-subset.ttf");
    CHECK(wide.load(wide_data));
    // Characters only the second font has get their width from there.
    const int without = ui::Canvas::measure(font, 40, "\u0633");
    ui::Font both;
    CHECK(both.load(data));
    both.set_fallback(&wide);
    CHECK(ui::Canvas::measure(both, 40, "\u0633") != without);
    test_stage();
    test_shell(both, preview_dir);
    test_subtitle_menu(both);
    for (const auto& line : ui::Canvas::wrap(both, 30, "many words in a row that do not fit into one line", 200))
        CHECK(ui::Canvas::measure(both, 30, line) <= 200);
    CHECK(ui::Canvas::wrap(both, 30, "a b c d e f g h i j k l m", 60, 2).size() == 2);

    std::vector<uint32_t> pixels(1920 * 1080);
    ui::Canvas c(pixels.data(), 1920, 1080, 1920);
    // Off-screen and malformed text must be clipped, not crash.
    c.text(font, -40, 5, 60, 0xFFFFFF, "clip");
    c.text(font, 1900, 1090, 60, 0xFFFFFF, "clip \xC3\xA9 \xFF\xE2\x82");
    CHECK(c.text(font, 0, 100, 30, 0xFFFFFF, std::string(200, 'w'), 300) <= 300);

    using app::Status;
    // More cards than fit: selecting a later one scrolls.
    std::vector<app::TestCard> cards{
        {"Network: where the time goes", Status::Pass,
         {"v3-cinemeta.strem.io: name 1000, again 1, connect 200, request 5000, again 400 ms",
          "cdn.jsdelivr.net: name 40, again 1, connect 20, request 300, again 200 ms",
          "raw.githubusercontent.com: name 40, again 1, connect 20, request 300, again 200 ms"}},
        {"MP4 over HTTPS, our own reader", Status::Fail,
         {"one", "two",
          "jsDelivr, first picture after 12000 ms, 16 requests (2 failed), 2.9 MB in 12000 ms, slowest "
          "4000 ms, longest wait 4000 ms"}},
        {"Videodec2: H.264 1080p", Status::Incomplete, {"one", "two", "gypq"}},
        {"HLS over HTTPS", Status::Running, {"sample line"}},
        {"MKV over HTTPS", Status::Idle, {"sample line"}}};
    for (int i = 0; i < 6; ++i) cards.push_back({"Another card", Status::Idle, {std::string(400, 'x')}});
    const auto home = [&](int selected, const char* file) {
        app::draw_home(c, font, cards, selected, "Log: /data/stremio-ps4-m0.log",
                       "Network libraries started in 1234 ms");
        if (preview_dir) write_ppm(std::string(preview_dir) + file, c);
    };
    home(1, "/home.ppm");
    const auto top = pixels;
    home(10, "/home-scrolled.ppm");
    CHECK(pixels != top);
    app::draw_player_bar(c, font, 65000, 130000, true, "1920x1080  frame 42  audio 40");
    if (preview_dir) write_ppm(std::string(preview_dir) + "/player.ppm", c);
    // The page while the film is opened, and the one of a pause.
    const auto coloured = [](int w, int h) {
        auto image = std::make_shared<ui::Image>();
        image->width = w, image->height = h;
        for (int i = 0; i < w * h; ++i) image->pixels.push_back(0xFF000000u | static_cast<uint32_t>((i % w) * 255 / w) << 16 | static_cast<uint32_t>((i / w) * 255 / h) << 8 | 90u);
        return std::shared_ptr<const ui::Image>(image);
    };
    app::FilmAbout about{"A Film With A Name", "1x11  The Episode", "2010  \u00b7  148 min  \u00b7  IMDb 8.8", "", coloured(200, 300), coloured(1920, 1080)};
    for (int i = 0; i < 60; ++i) about.description += "some words about it ";
    app::PlayerBar paused;
    paused.title = "A Film With A Name", paused.position_ms = 3600000, paused.duration_ms = 8880000, paused.paused = true;
    for (const char* language : {"en", "ar"}) {
        ui::set_language(language);
        if (ui::arabic()) about.logo = coloured(400, 106);
        app::draw_player_page(c, font, about.name, "Opening...", "", false, true, &about);
        if (preview_dir) write_ppm(std::string(preview_dir) + "/opening-" + language + ".ppm", c);
        c.image(0, 0, *about.background);
        draw_paused(c, font, about, paused);
        draw_player_bar(c, font, paused);
        if (preview_dir) write_ppm(std::string(preview_dir) + "/paused-" + language + ".ppm", c);
    }
    // Nothing is known about a file.
    draw_paused(c, font, {}, paused);
    ui::set_language("");
    app::draw_player_bar(c, font, 5, 0, false, "");  // unknown duration
    {
        // The longest hints.
        app::PlayerBar bar;
        bar.title = "Film", bar.position_ms = 65000, bar.duration_ms = 7200000;
        bar.sound = "Japanese, [Group-name]_AAC (1/3) and more", bar.subtitles = "Chinese (traditional)", bar.speed = 125, bar.sources = true;
        bar.chapter = "2/5: Opening", bar.marks = {600000, 690000, 3000000};
        for (const char* language : {"en", "ar"}) {
            ui::set_language(language);
            app::draw_player_bar(c, both, bar);
            app::draw_skip(c, both, "Skip the opening");
            if (preview_dir) write_ppm(std::string(preview_dir) + "/bar-" + language + ".ppm", c);
        }
        ui::set_language("");
    }

    test_stretch();
    test_sound_menu(font, preview_dir);
    test_source_menu(both, preview_dir);

    // The numbers of the player: what is not known is not made up.
    {
        app::PlayerFacts facts;
        const auto value = [&](const char* name) {
            for (const auto& [n, v] : app::facts_lines(facts)) if (n == name) return v;
            return std::string("missing");
        };
        CHECK(value("Picture") == "0x0" && value("Drawing") == "not measured yet" && value("Sync") == "nothing to compare with");
        facts.container = "matroska";
        CHECK(value("File") == "matroska");
        facts.first_picture_ms = 2340;
        CHECK(value("File") == "matroska, first picture after 2.3 s");
        facts.paused = true;
        CHECK(value("Sync") == "paused");
        facts.width = 1920, facts.height = 1080, facts.pictures_a_second = 24000.0 / 1001, facts.kbit_a_second = 5250;
        facts.has_sync = true, facts.sync_ms = -12, facts.draw_ms = 7.16, facts.copy_ms = 2.5, facts.decode_ms = 5, facts.colors = "HDR colours";
        facts.ahead_video_ms = 8100, facts.ahead_sound_ms = 400, facts.ahead_bytes = 3 << 20;
        facts.shown = 100, facts.dropped = 2, facts.free_video = 900u << 20;
        CHECK(value("Picture") == "1920x1080, 23.98 a second, 5.2 Mbit/s" || value("Picture") == "1920x1080, 23.98 a second, 5.3 Mbit/s");
        CHECK(value("Sync") == "picture -12 ms" && value("Drawing") == "7.2 ms, copying 2.5, decoding 5.0, of 41.7, HDR colours");
        CHECK(value("Read ahead") == "8.1 s of pictures, 0.4 s of sound, 3.0 MB");
        CHECK(value("Shown") == "100, 2 dropped, 0 stalls, 0 new decoders" && value("Free memory") == "0 MB, for video 900 MB");
        // All of it fits, whatever a file calls itself.
        facts.container = std::string(400, 'W');
        std::vector<uint32_t> own(static_cast<size_t>(app::kFactsWidth) * (app::kFactsHeight + 1), 7);
        ui::Canvas panel(own.data(), app::kFactsWidth, app::kFactsHeight, app::kFactsWidth);
        app::draw_player_facts(panel, font, facts);
        const auto background = own[static_cast<size_t>(app::kFactsWidth) * (app::kFactsHeight - 1)];
        CHECK(std::all_of(own.end() - 5 * app::kFactsWidth, own.end() - app::kFactsWidth, [&](uint32_t p) { return p == background; }));
        CHECK(std::all_of(own.end() - app::kFactsWidth, own.end(), [](uint32_t p) { return p == 7; }));
        const auto from = platform::now_us();
        for (int i = 0; i < 100; ++i) app::draw_player_facts(panel, font, facts);
        std::printf("the numbers of the player take %.2f ms to draw\n", static_cast<double>(platform::now_us() - from) / 100000);
    }

    // Subtitles stay inside the picture, however long they are.
    for (const std::string& text : {std::string("First line\nDeuxi\u00e8me ligne : \u00e9 \u00e0"), std::string(3000, 'w'),
                                    std::string("many words ") + std::string(900, 'i'), std::string("\n\n"), std::string()}) {
        std::fill(pixels.begin(), pixels.end(), 0xFF336699u);
        app::draw_subtitle(c, font, text, 240, 100, 1440, 800);
        bool drawn = false;
        for (int y = 0; y < c.height(); ++y)
            for (int x = 0; x < c.width(); ++x) {
                const bool changed = c.row(y)[x] != 0xFF336699u;
                CHECK(!changed || (x >= 230 && x < 1690 && y >= 100 && y < 900));
                drawn |= changed;
            }
        CHECK(drawn == (text.find_first_not_of('\n') != std::string::npos));
        if (preview_dir && text[0] == 'F') write_ppm(std::string(preview_dir) + "/subtitle.ppm", c);
    }
}

}  // namespace

void test_request_queue() {
    using stremio::WebRequest;
    using Kind = WebRequest::Kind;
    stremio::RequestQueue queue(6);
    WebRequest r;
    CHECK(!queue.next(r));
    const auto push = [&](uint64_t id, Kind kind) { queue.push({id, "GET", "https://a/" + std::to_string(id), "", kind, {}}); };
    for (uint64_t id = 1; id <= 40; ++id) push(id, Kind::Ahead);
    // Half of the workers at most, so that who comes now does not wait.
    std::vector<WebRequest> ahead(3);
    for (auto& a : ahead) CHECK(queue.next(a) && a.kind == Kind::Ahead);
    CHECK(ahead[0].id == 1 && ahead[2].id == 3 && !queue.next(r));
    push(100, Kind::List), push(101, Kind::List), push(102, Kind::List), push(200, Kind::Now), push(201, Kind::Now);
    CHECK(queue.next(r) && r.id == 200 && queue.next(r) && r.id == 201);
    CHECK(queue.next(r) && r.id == 100 && queue.next(r) && r.id == 101 && !queue.next(r));  // one is left for the page of a film
    queue.done(ahead[0]);
    CHECK(queue.next(r) && r.id == 102 && !queue.next(r));
    for (int i = 0; i < 3; ++i) queue.done(r);  // the lists
    CHECK(queue.next(r) && r.id == 4 && r.kind == Kind::Ahead);
    // Wanted now after all: one request, both get the answer.
    const size_t before = queue.size();
    queue.push({300, "GET", "https://a/30", "", Kind::Now, {}});
    CHECK(queue.size() == before && queue.next(r) && r.id == 300 && r.others == std::vector<uint64_t>{30});
    push(29, Kind::Ahead);  // twice ahead stays as it is
    CHECK(queue.size() == before);
}

int main(int argc, char** argv) {
    test_image_loader();
    test_troubled();
    test_source_watch();
    test_translation();
    test_timing();
    test_release_match();
    test_shade();
    test_manifest();
    test_yuv();
    test_scaling();
    test_deep_colours();
    test_hdr_colours();
    test_hevc_transfer();
    test_packed();
    test_log_text();
    test_vobsub();
    test_local_server();
    test_piece_buffer();
    test_large_read();
    test_expected_pieces();
    test_torrent_parts();
    test_torrent();
    test_server();
    test_subtitle_files();
    test_names();
    test_films();
    test_experience();
    test_start_guard();
    test_streams();
    test_subtitle_pictures();
    test_drawing_in_parts();
    test_decoder_limits();
    test_subtitles();
    test_utf8();
    test_http_errors();
    test_run_check();
    test_block_cache();
    test_frame_order();
    test_arabic();
    test_words();
    test_web();
    test_patience();
    test_request_queue();
    test_chapters();
    test_files();
    test_images();
    test_round();
    test_screens(argc > 1 ? argv[1] : nullptr);
    std::puts("all tests passed");
}
