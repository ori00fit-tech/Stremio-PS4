// Host tests for the platform-independent code. With an argument, also writes
// PPM previews of the screens into that directory.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <algorithm>
#include <random>

#include "app/m0_screen.h"
#include "network/block_cache.h"
#include "network/http_error.h"
#include "player/frame_order.h"
#include "player/h264.h"
#include "player/run_check.h"
#include "player/subtitles.h"
#include "player/yuv.h"
#include "stremio/addons/manifest.h"
#include "ui/canvas.h"
#include "ui/utf8.h"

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
    CHECK(player::ass_text("5,0,Default,,0,0,0,,{\\i1\\nx}Hello, you\\Nthere{\\i0}") == "Hello, you\nthere");
    CHECK(player::ass_text("5,0,Default").empty() && player::ass_text("5,0,D,,0,0,0,,{\\p1}m 0 0 l 1 1").empty());
    std::mt19937 rng(7);
    const std::string pieces = "0123:,.->\n\r <{\\}&;a\xC3\xA9";
    for (int round = 0; round < 3000; ++round) {
        std::string junk = "00:00:01,000 --> 00:00:02,000\n";
        for (unsigned n = rng() % 60; n > 0; --n) junk += pieces[rng() % pieces.size()];
        parse_subtitles(junk);
        player::ass_text(junk);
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
        if (!cache.next(block)) return false;
        uint8_t* to = cache.begin(block);
        CHECK(to && cache.length(block) > 0);
        std::memcpy(to, &file[block * 1000], cache.length(block));
        cache.finish(block, ok);
        ++fetched;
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

    uint64_t total = 0;
    const auto range = [&](const char* text) {
        return network::parse_content_range(text, std::strlen(text), total);
    };
    CHECK(range("HTTP/1.1 206 Partial Content\r\nContent-Range: bytes 0-9/3075427\r\nX: 1/2\r\n") &&
          total == 3075427);
    CHECK(range("content-range: bytes 0-9/12") && total == 12);
    CHECK(!range("HTTP/1.1 200 OK\r\nX: 1/2\r\n") && !range("Content-Range: bytes 0-9/*\r\n"));
    CHECK(!range("Content-Range: bytes\r\nX: 1/2\r\n") && !range(""));
}

void test_h264() {
    // Delimiter, SPS (High, level 4.1), slice | delimiter, slice.
    const std::vector<uint8_t> s{0, 0, 0, 1, 9, 0xF0, 0, 0, 0, 1, 0x67, 100, 0, 41, 1, 0, 0, 1, 0x65, 7,
                                 0, 0, 0, 1, 9, 0xF0, 0, 0, 1, 0x41, 5};
    const auto units = player::split_access_units(s.data(), s.size());
    CHECK(units.size() == 2 && units[0].offset == 0 && units[0].size == 20);
    CHECK(units[1].offset == 20 && units[1].size == 11);
    uint32_t profile = 0, level = 0;
    CHECK(player::find_profile(s.data(), s.size(), profile, level) && profile == 100 && level == 41);
    CHECK(!player::find_profile(s.data(), 9, profile, level));
    for (size_t n = 0; n < s.size(); ++n) player::split_access_units(s.data(), n);

    // zlib.adler32(b"abc" * 5000, 0) and the empty input.
    std::string text;
    for (int i = 0; i < 5000; ++i) text += "abc";
    const auto* bytes = reinterpret_cast<const uint8_t*>(text.data());
    CHECK(player::adler32(0, bytes, text.size()) == 0xBA436F7Au);
    CHECK(player::adler32(player::adler32(0, bytes, 7001), bytes + 7001, text.size() - 7001) == 0xBA436F7Au);
    CHECK(player::adler32(5, bytes, 0) == 5);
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

void test_screens(const char* preview_dir) {
    ui::Font font;
    CHECK(!font.load({}));
    const auto data = read(std::string(SOURCE_DIR) + "/assets/fonts/Gontserrat-Regular.ttf");
    CHECK(font.load(data));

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
    app::draw_player_bar(c, font, 5, 0, false, "");  // unknown duration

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

int main(int argc, char** argv) {
    test_manifest();
    test_yuv();
    test_scaling();
    test_deep_colours();
    test_drawing_in_parts();
    test_subtitles();
    test_utf8();
    test_http_errors();
    test_run_check();
    test_block_cache();
    test_h264();
    test_frame_order();
    test_screens(argc > 1 ? argv[1] : nullptr);
    std::puts("all tests passed");
}
