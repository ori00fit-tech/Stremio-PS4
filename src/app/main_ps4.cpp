// M0.2 feasibility build: runs each risky building block on the real console and
// shows what happened.
#include <orbis/Pad.h>
#include <orbis/SystemService.h>
#include <orbis/libkernel.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "app/log.h"
#include "app/m0_screen.h"
#include "input/pad_ps4.h"
#include "network/http_ps4.h"
#include "network/relay_ps4.h"
#include "network/remote_file_ps4.h"
#include "network/timing_ps4.h"
#include "player/frame_order.h"
#include "player/h264.h"
#include "player/player_ps4.h"
#include "player/run_check.h"
#include "player/videodec2_ps4.h"
#include "stremio/addons/manifest.h"
#include "ui/display_ps4.h"

namespace {

using app::Status;

constexpr char kCinemetaUrl[] = "https://v3-cinemeta.strem.io/manifest.json";
constexpr char kApiUrl[] = "https://api.strem.io/";
// The clips in testdata/, at the commit that added them, from two servers.
#define MEDIA_COMMIT "7275a8cd11b68824d38c8e40def059a52af13dde"
constexpr char kMediaServer[] =
    "https://cdn.jsdelivr.net/gh/ori00fit-tech/Stremio-PS4@" MEDIA_COMMIT "/testdata/";
constexpr char kMediaServer2[] =
    "https://raw.githubusercontent.com/ori00fit-tech/Stremio-PS4/" MEDIA_COMMIT "/testdata/";
constexpr struct { const char* host; const char* url; } kTimingTargets[] = {
    {"v3-cinemeta.strem.io", kCinemetaUrl},
    {"cdn.jsdelivr.net",
     "https://cdn.jsdelivr.net/gh/ori00fit-tech/Stremio-PS4@" MEDIA_COMMIT "/testdata/hls/clip.m3u8"},
    {"raw.githubusercontent.com",
     "https://raw.githubusercontent.com/ori00fit-tech/Stremio-PS4/" MEDIA_COMMIT "/testdata/hls/clip.m3u8"},
};
// Public test hosts whose certificates must be refused.
constexpr struct { const char* url; const char* fault; } kBadHosts[] = {
    {"https://self-signed.badssl.com/", "self-signed"},
    {"https://untrusted-root.badssl.com/", "unknown CA"},
    {"https://wrong.host.badssl.com/", "wrong host"},
    {"https://expired.badssl.com/", "expired"},
};
// What scripts/make-test-clip.sh and make-network-clips.sh produce: 20 s, 30 fps, 48 kHz.
constexpr uint64_t kClipMs = 20 * 1000;
// The MP4 timestamps start at 66.7 ms for video (B-frames) and 21.3 ms for
// sound (encoder delay). An edit list corrects that, but AvPlayer ignores it, so
// equal timestamps mean a picture this much too late. HLS timestamps are right.
constexpr int64_t kMp4PictureDelayUs = 66667 - 21333, kHlsPictureDelayUs = 0;
constexpr uint32_t kClipFrames = 20 * 30, kClipAudioBlocks = 20 * 48000 / 1024;
constexpr char kVideoPath[] = "/app0/assets/m0/test.mp4";
constexpr char kStreamPath[] = "/app0/assets/m0/test.h264";
constexpr char kIndexPath[] = "/app0/assets/m0/test.index";
constexpr int kStreamWidth = 1920, kStreamHeight = 1080;
constexpr char kManifestPath[] = "/app0/assets/m0/manifest.json";
constexpr char kFontPath[] = "/app0/assets/fonts/Gontserrat-Regular.ttf";

std::string format(const char* f, ...) __attribute__((format(printf, 1, 2)));
std::string format(const char* f, ...) {
    char buffer[512];
    va_list args;
    va_start(args, f);
    std::vsnprintf(buffer, sizeof buffer, f, args);
    va_end(args);
    return buffer;
}

std::string describe(const network::HttpResult& r) {
    std::string text = format("0x%08X, TLS 0x%08X/0x%X, net 0x%X", static_cast<unsigned>(r.error),
                              static_cast<unsigned>(r.ssl_error), r.ssl_detail,
                              static_cast<unsigned>(r.net_error));
    const std::string detail = network::certificate_detail(r.ssl_detail);
    return detail.empty() ? text : text + " (" + detail + ")";
}

bool read_file(const char* path, std::vector<uint8_t>& out) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    out.clear();
    uint8_t chunk[16 * 1024];
    for (size_t n; (n = std::fread(chunk, 1, sizeof chunk, f)) > 0;)
        out.insert(out.end(), chunk, chunk + n);
    const bool ok = !std::ferror(f);
    std::fclose(f);
    return ok;
}

// Checksum of the visible part of an NV12 picture whose colour plane starts at
// `chroma_row`, comparable with make-h264-test.sh.
uint32_t checksum(const uint8_t* picture, uint32_t pitch, uint32_t chroma_row) {
    uint32_t sum = 0;
    for (int y = 0; y < kStreamHeight; ++y)
        sum = player::adler32(sum, picture + size_t{pitch} * static_cast<size_t>(y), kStreamWidth);
    for (int y = 0; y < kStreamHeight / 2; ++y)
        sum = player::adler32(sum, picture + size_t{pitch} * (chroma_row + static_cast<size_t>(y)),
                              kStreamWidth);
    return sum;
}

class App {
public:
    int run();

private:
    // The five new tests come first; Triangle runs them in this order, the ones
    // that hand most control to a system library last.
    enum Card { kTiming, kReader, kDecode, kHls, kRelayMp4, kHttps, kApi, kTls, kJson, kController, kVideo };
    static constexpr int kNewTests = 5;
    struct Playback {
        int64_t picture_delay_us = 0;  // in: what the file's timestamps leave out
        uint32_t first_picture_ms = 0;
        double convert_ms = 0, present_ms = 0;
    };

    void draw() {
        auto canvas = display_.canvas();
        app::draw_home(canvas, font_, cards_, selected_, app::log_path(), note_);
        display_.present();
    }
    void finish(Card card, Status status) {
        cards_[card].status = status;
        app::logf("== %s: %s", cards_[card].title.c_str(),
                  status == Status::Pass ? "PASS" : status == Status::Fail ? "FAIL" : "INCOMPLETE");
        for (const auto& line : cards_[card].lines) app::logf("   %s", line.c_str());
    }
    void run_selected();
    void run_http(Card card, const char* url);
    void run_tls();
    void run_json();
    void run_controller();
    static player::Run clip_run();
    void play(const player::Source& source, player::Run& run, Playback& result);
    void report_video(Card card, const player::Run& run, const std::string& third_line);
    void run_video();
    void run_stream(Card card, const char* file, int64_t picture_delay_us);
    void run_timing();
    void run_decode();

    ui::Display display_;
    ui::Font font_;
    std::vector<uint8_t> font_data_;
    input::Pad pad_;
    network::HttpClient http_;
    player::Player player_;
    std::string downloaded_manifest_;
    std::string note_ = APP_VERSION;
    bool timed_before_ = false;
    int selected_ = 0;
    std::vector<app::TestCard> cards_{
        {"Network: where the time goes", Status::Idle, {"Name lookup, connection and request, each twice. Run it first after starting the app"}},
        {"MP4 over HTTPS, our own reader", Status::Idle, {"720p clip with sound, read ahead by us, played by AvPlayer"}},
        {"Videodec2: H.264 1080p", Status::Idle, {"Decodes 600 pictures without AvPlayer and compares each with FFmpeg's. No sound"}},
        {"HLS through our local relay", Status::Idle, {"The clip as a playlist of five parts: HTTPS by us, AvPlayer reads from 127.0.0.1"}},
        {"MP4 through our local relay", Status::Idle, {"The same clip as one file, to tell HLS problems from HTTP problems"}},
        {"HTTPS: Cinemeta add-on", Status::Idle, {kCinemetaUrl}},
        {"HTTPS: Stremio account API", Status::Idle, {kApiUrl}},
        {"TLS: refuses bad certificates", Status::Idle, {"Self-signed, unknown CA, wrong host and expired must all be refused"}},
        {"JSON: add-on manifest", Status::Idle, {"Parses the bundled manifest and the downloaded one"}},
        {"DualShock 4", Status::Idle, {"Press all direction and shape buttons"}},
        {"Video: H.264 1080p + AAC", Status::Idle, {"Plays a bundled 20 s clip: one beep and one flash every second"}},
    };
};

void App::run_http(Card card, const char* url) {
    auto& lines = cards_[card].lines;
    lines = {url};
    const network::HttpResult r = http_.get(url);
    if (r.ok) {
        lines.push_back(format("HTTP %d, %lu bytes, %u ms, certificate verified", r.status,
                               static_cast<unsigned long>(r.body.size()), r.milliseconds));
        if (card == kHttps && r.status == 200) downloaded_manifest_ = r.body;
    } else {
        lines.push_back(std::string(network::cause_text(r.cause())) + "  " + describe(r));
        const std::time_t now = std::time(nullptr);
        char date[32] = "?";
        if (const std::tm* utc = std::gmtime(&now))
            std::strftime(date, sizeof date, "%Y-%m-%d %H:%M", utc);
        // A wrong clock makes valid certificates look expired.
        lines.push_back(format("%s after %u ms, console clock %s UTC", r.step, r.milliseconds, date));
    }
    // For the API any answer proves the TLS connection; the root has no page.
    finish(card, r.ok && (card == kApi || r.status == 200) ? Status::Pass : Status::Fail);
}

// Refusing bad certificates only means something if good ones are accepted, and
// only when the certificate is the reason: a timeout proves nothing.
void App::run_tls() {
    auto& lines = cards_[kTls].lines;
    const network::HttpResult good = http_.get(kCinemetaUrl);
    lines = {good.ok ? "Good certificate: accepted"
                     : std::string("Good certificate: ") + network::cause_text(good.cause()) + "  " +
                           describe(good)};
    int refused = 0;
    std::string accepted, unclear;
    for (const auto& host : kBadHosts) {
        const network::HttpResult r = http_.get(host.url);
        app::logf("tls: %s -> %s %s", host.url, r.ok ? "ACCEPTED" : network::cause_text(r.cause()),
                  describe(r).c_str());
        if (r.ok) accepted += std::string(accepted.empty() ? "" : ", ") + host.fault;
        else if (r.cause() == network::Cause::Certificate) ++refused;
        else unclear += std::string(unclear.empty() ? "" : ", ") + host.fault;
    }
    lines.push_back(format("Refused because of the certificate: %d of %d", refused,
                           static_cast<int>(std::size(kBadHosts))));
    if (!accepted.empty()) lines.push_back("ACCEPTED, must not be: " + accepted);
    else if (!unclear.empty()) lines.push_back("Failed for another reason, see log: " + unclear);
    finish(kTls, !accepted.empty()                ? Status::Fail
                 : good.ok && unclear.empty()     ? Status::Pass
                                                  : Status::Incomplete);
}

void App::run_json() {
    auto& lines = cards_[kJson].lines;
    lines.clear();
    bool pass = true;
    const auto check = [&](const char* label, const std::string& text) {
        stremio::Manifest m;
        std::string error;
        if (stremio::parse_manifest(text, m, error)) {
            lines.push_back(format("%s: PASS, %s %s, %lu resources, %lu catalogs", label, m.name.c_str(),
                                   m.version.c_str(), static_cast<unsigned long>(m.resources.size()),
                                   static_cast<unsigned long>(m.catalogs.size())));
        } else {
            lines.push_back(format("%s: FAIL, %s", label, error.c_str()));
            pass = false;
        }
    };
    std::vector<uint8_t> file;
    if (read_file(kManifestPath, file)) {
        check("Bundled", std::string(file.begin(), file.end()));
    } else {
        lines.push_back(format("Bundled: FAIL, cannot read %s", kManifestPath));
        pass = false;
    }
    if (downloaded_manifest_.empty()) lines.push_back("Downloaded: NOT RUN, run the Cinemeta test first");
    else check("Downloaded", downloaded_manifest_);
    finish(kJson, !pass                          ? Status::Fail
                  : downloaded_manifest_.empty() ? Status::Incomplete
                                                 : Status::Pass);
}

void App::run_controller() {
    static const struct { uint32_t bit; const char* name; } buttons[] = {
        {ORBIS_PAD_BUTTON_UP, "Up"},           {ORBIS_PAD_BUTTON_DOWN, "Down"},
        {ORBIS_PAD_BUTTON_LEFT, "Left"},       {ORBIS_PAD_BUTTON_RIGHT, "Right"},
        {ORBIS_PAD_BUTTON_TRIANGLE, "Triangle"}, {ORBIS_PAD_BUTTON_CIRCLE, "Circle"},
        {ORBIS_PAD_BUTTON_CROSS, "Cross"},     {ORBIS_PAD_BUTTON_SQUARE, "Square"},
    };
    auto& lines = cards_[kController].lines;
    uint32_t seen = 0;
    for (;;) {
        std::string missing;
        for (const auto& b : buttons)
            if (!(seen & b.bit)) missing += (missing.empty() ? "" : ", ") + std::string(b.name);
        if (missing.empty()) {
            lines = {"All direction and shape buttons work"};
            finish(kController, Status::Pass);
            return;
        }
        lines = {"Press: " + missing, "Options stops the test"};
        draw();  // waits for vsync
        pad_.poll();
        if (pad_.pressed() & ORBIS_PAD_BUTTON_OPTIONS) {
            lines = {"Stopped. Not seen: " + missing};
            finish(kController, Status::Fail);
            return;
        }
        seen |= pad_.pressed();
    }
}

// Plays until the end or until it fails and records what happened in `run`.
void App::play(const player::Source& source, player::Run& run, Playback& result) {
    using State = player::Player::State;
    const uint64_t opened_at = sceKernelGetProcessTime();
    player_.open(source);

    uint64_t convert_us = 0, present_us = 0;
    uint32_t drawn = 0;
    uint64_t shown_at = 0;
    auto canvas = display_.canvas();
    const player::Rect area{0, 0, canvas.width(), canvas.height() - app::kPlayerBarHeight};

    while (player_.state() == State::Opening || player_.state() == State::Playing) {
        pad_.poll();
        const uint32_t pressed = pad_.pressed();
        bool redraw = false;
        if (pressed & ORBIS_PAD_BUTTON_CIRCLE) {
            run.interrupted = true;
            break;
        }
        if (pressed & ORBIS_PAD_BUTTON_CROSS) {
            player_.set_paused(!player_.paused());
            run.interrupted = true;
            redraw = drawn > 0;
        }
        const uint64_t position = player_.position_ms();
        if (pressed & (ORBIS_PAD_BUTTON_LEFT | ORBIS_PAD_BUTTON_RIGHT)) run.interrupted = true;
        if (pressed & ORBIS_PAD_BUTTON_LEFT) player_.seek(position > 5000 ? position - 5000 : 0);
        if ((pressed & ORBIS_PAD_BUTTON_RIGHT) && position + 5000 < player_.duration_ms())
            player_.seek(position + 5000);

        player::Nv12Image image;
        const bool new_frame = player_.update(image);
        if (new_frame) {
            const uint64_t start = sceKernelGetProcessTime();
            if (drawn == 0) {
                result.first_picture_ms = static_cast<uint32_t>((start - opened_at) / 1000);
                canvas.rect(0, 0, canvas.width(), canvas.height(), 0);
            }
            player::Rect rect = player::fit(image.width, image.height, area.w, area.h);
            player::draw_nv12(image, canvas.row(0), canvas.stride(), rect);
            convert_us += sceKernelGetProcessTime() - start;
            ++drawn;
            redraw = true;
        }
        if (!redraw) {
            sceKernelUsleep(1000);
            continue;
        }
        const auto s = player_.stats();
        app::draw_player_bar(canvas, font_, player_.position_ms(), player_.duration_ms(),
                             player_.paused(),
                             format("%ux%u  frame %u  audio %u  sync %+.0f ms  convert %.1f ms", s.width,
                                    s.height, s.video_frames, s.audio_blocks,
                                    run.sync.smoothed_ms(),
                                    drawn ? static_cast<double>(convert_us) / drawn / 1000 : 0.0));
        const uint64_t start = sceKernelGetProcessTime();
        display_.present();
        const uint64_t now = sceKernelGetProcessTime();
        present_us += now - start;
        if (!new_frame) continue;
        if (shown_at && now - shown_at > run.longest_gap_us) run.longest_gap_us = now - shown_at;
        shown_at = now;
        int64_t offset = 0;
        if (player_.sync_offset(offset)) run.sync.add(offset + result.picture_delay_us);
    }

    run.finished = player_.state() == State::Finished;
    if (player_.state() == State::Failed) run.error = player_.error();
    player_.close();  // first: closing can fail too, and settles the memory counters
    const auto s = player_.stats();
    run.frames = s.video_frames;
    run.audio_blocks = s.audio_blocks;
    run.audio_errors = s.audio_errors;
    run.failed_allocations = s.heap_failures;
    run.bad_frees = s.heap_bad_frees;
    run.first_frame_ms = s.first_frame_ms;
    run.last_frame_ms = player_.position_ms();
    run.unfreed_bytes = s.heap_live;
    run.stop_result = s.stop_result;
    run.close_result = s.close_result;
    result.convert_ms = drawn ? static_cast<double>(convert_us) / drawn / 1000 : 0;
    result.present_ms = drawn ? static_cast<double>(present_us) / drawn / 1000 : 0;
}

void App::report_video(Card card, const player::Run& run, const std::string& third_line) {
    const auto s = player_.stats();
    std::vector<std::string> problems;
    const player::Verdict verdict = player::judge(run, problems);
    std::string summary;
    for (const auto& p : problems) summary += (summary.empty() ? "" : "; ") + p;
    if (summary.empty())
        summary = verdict == player::Verdict::Pass
                      ? "Measurements are good. Confirm by eye and ear: colours, motion, beep with flash"
                      : "Stopped, paused or seeked: play it once untouched to finish the test";
    cards_[card].lines = {
        summary,
        format("%u/%u frames %ux%u, %u/%u audio blocks, sync worst %+.0f ms, longest gap %lu ms",
               run.frames, run.expected_frames, s.width, s.height, run.audio_blocks,
               run.expected_audio_blocks, run.sync.worst_ms(),
               static_cast<unsigned long>(run.longest_gap_us / 1000)),
        third_line};
    finish(card, verdict == player::Verdict::Pass   ? Status::Pass
                 : verdict == player::Verdict::Fail ? Status::Fail
                                                    : Status::Incomplete);
}

player::Run App::clip_run() {
    player::Run run;
    run.length_ms = kClipMs;
    run.expected_frames = kClipFrames;
    run.expected_audio_blocks = kClipAudioBlocks;
    return run;
}

void App::run_video() {
    player::Source source;
    source.path = kVideoPath;
    player::Run run = clip_run();
    Playback playback;
    playback.picture_delay_us = kMp4PictureDelayUs;
    play(source, run, playback);
    const auto s = player_.stats();
    report_video(kVideo, run,
                 format("convert %.1f ms, present %.1f ms, memory peak %.1f MB, not freed %.1f MB, "
                        "warning 0x%08X",
                        playback.convert_ms, playback.present_ms,
                        static_cast<double>(s.heap_peak) / (1 << 20),
                        static_cast<double>(s.heap_live) / (1 << 20), static_cast<unsigned>(s.warning)));
}

// A clip from the network. AvPlayer refuses https:// addresses (0x806A0002), so it
// reads either through our file callbacks or from our relay. Tries the next address only while no picture has appeared, so that one unsuitable
// server does not decide the question.
void App::run_stream(Card card, const char* file, int64_t picture_delay_us) {
    const bool own_reader = card == kReader;
    // The library may need our HTTP contexts or bring its own.
    const struct { const char* server; const char* name; bool contexts; } attempts[] = {
        {kMediaServer, "jsDelivr", false},
        {kMediaServer2, "GitHub", false},
        {kMediaServer, "jsDelivr with our HTTP contexts", true},
    };
    std::string failures;
    player::Run run;
    for (const auto& attempt : attempts) {
        if (own_reader && attempt.contexts) break;  // would only repeat the first
        cards_[card].lines = {std::string("Opening from ") + attempt.name + ", Circle stops"};
        draw();
        const std::string url = std::string(attempt.server) + file;
        run = clip_run();
        Playback playback;
        playback.picture_delay_us = picture_delay_us;
        player::Source source;
        // With our reader the name only tells AvPlayer the format; an address could
        // make it open the connection itself.
        source.path = own_reader ? std::string("/stream/") + file : url;
        std::string network;
        const uint64_t start = sceKernelGetProcessTime();
        std::unique_ptr<network::RemoteFile> remote;
        std::unique_ptr<network::Relay> relay;
        const int rc = http_.init();
        if (rc < 0) {
            run.error = format("%s failed 0x%08X", http_.failed_step(), static_cast<unsigned>(rc));
            break;
        }
        if (own_reader) {
            remote = std::make_unique<network::RemoteFile>(http_, url);
            if (!remote->open()) {
                const auto& e = remote->last_error();
                run.error = format("%s: %s, HTTP %d, %s", e.step, network::cause_text(e.cause()),
                                   e.status, describe(e).c_str());
            }
            source.bytes = remote.get();
        } else {
            relay = std::make_unique<network::Relay>(http_, attempt.server);
            const int code = relay->start();
            if (code < 0)
                run.error = format("relay: %s 0x%08X", relay->failed_step(), static_cast<unsigned>(code));
            source.path = relay->address() + file;
            if (attempt.contexts) {
                source.http_context = http_.http_context();
                source.ssl_context = http_.ssl_context();
            }
        }
        const auto opened_ms = static_cast<uint32_t>((sceKernelGetProcessTime() - start) / 1000);
        if (run.error.empty()) play(source, run, playback);
        app::logf("stream: %s: %u frames, first picture %u ms after opening for %u ms, error '%s'",
                  url.c_str(), run.frames, playback.first_picture_ms, opened_ms, run.error.c_str());
        network = format("%s, first picture after %u ms", attempt.name,
                         opened_ms + playback.first_picture_ms);
        if (remote) {
            const auto s = remote->stats();
            const auto& e = remote->last_error();
            network += format(", %u requests (%u failed), %.1f MB in %u ms, slowest %u ms, longest wait %u ms",
                              s.requests, s.failures, static_cast<double>(s.bytes) / (1 << 20),
                              s.busy_ms, s.slowest_ms, s.longest_wait_ms);
            if (s.failures > 0 && !e.ok)
                app::logf("stream: last failed request: %s, HTTP %d, %s", e.step, e.status,
                          describe(e).c_str());
        }
        if (relay) {
            const auto s = relay->stats();
            network += format(", %u connections, %u requests (%u failed), %.1f MB", s.connections,
                              s.requests, s.failures, static_cast<double>(s.bytes) / (1 << 20));
            app::logf("stream: relay: %u connections, %u requests, %u failed, %lu bytes, last failure "
                      "HTTP %d 0x%08X",
                      s.connections, s.requests, s.failures, s.bytes, s.last_status,
                      static_cast<unsigned>(s.last_error));
        }
        cards_[card].lines = {network};
        if (run.frames > 0 || run.interrupted) {
            report_video(card, run, network);
            return;
        }
        failures += std::string(failures.empty() ? "" : " | ") + attempt.name + ": " +
                    (run.error.empty() ? "no picture" : run.error);
        if (relay) failures += format(", %u requests", relay->stats().requests);
    }
    cards_[card].lines = {"No picture from any address", failures.empty() ? run.error : failures};
    finish(card, Status::Fail);
}

// Splits the time to reach a server into its parts. Run it first after starting
// the app: only then does it show the cold start.
void App::run_timing() {
    auto& lines = cards_[kTiming].lines;
    lines = {"Measuring..."};
    draw();
    const uint64_t start = sceKernelGetProcessTime();
    const int rc = http_.init();
    const auto init_ms = static_cast<uint32_t>((sceKernelGetProcessTime() - start) / 1000);
    app::logf("timing: network libraries ready after %u ms -> 0x%08X", init_ms, static_cast<unsigned>(rc));
    if (!timed_before_) note_ = format("Network libraries started in %u ms", init_ms);
    app::logf("timing: this is the %s run", timed_before_ ? "repeated" : "first");
    timed_before_ = true;
    if (rc < 0) {
        lines = {format("%s failed 0x%08X", http_.failed_step(), static_cast<unsigned>(rc))};
        finish(kTiming, Status::Fail);
        return;
    }
    lines.clear();
    bool pass = true;
    for (const auto& target : kTimingTargets) {
        const network::HostTiming t = network::measure_host(target.host);
        const network::HttpResult first = http_.get(target.url), second = http_.get(target.url);
        std::string text = format("%s: name %u, again %u, connect %u, request %u, again %u ms", target.host,
                                  t.dns_ms, t.dns_again_ms, t.connect_ms, first.milliseconds,
                                  second.milliseconds);
        if (t.failed_step)
            text += format("  %s 0x%08X", t.failed_step, static_cast<unsigned>(t.error));
        for (const auto* r : {&first, &second})
            if (!r->ok) text += std::string("  ") + network::cause_text(r->cause()) + " " + describe(*r);
        pass = pass && !t.failed_step && first.ok && second.ok;
        lines.push_back(text);
    }
    finish(kTiming, pass ? Status::Pass : Status::Fail);
}

// Decodes the bundled clip's video with Videodec2, puts the pictures into display
// order and compares each with FFmpeg's. H.264 decoding is exact, so equal
// checksums prove it is right.
void App::run_decode() {
    auto& lines = cards_[kDecode].lines;
    const auto stop = [&](Status status, const std::string& text) {
        lines = {text};
        finish(kDecode, status);
    };
    std::vector<uint8_t> stream, index;
    if (!read_file(kStreamPath, stream) || !read_file(kIndexPath, index))
        return stop(Status::Fail, "Cannot read the bundled stream");
    index.push_back(0);
    std::vector<uint64_t> times;  // decoding order
    std::vector<uint32_t> sums;   // display order
    for (const char* at = reinterpret_cast<const char*>(index.data()); *at;) {
        char* end = nullptr;
        times.push_back(std::strtoull(at, &end, 10));
        sums.push_back(static_cast<uint32_t>(std::strtoul(end, &end, 16)));
        if (end == at) break;
        for (at = end; *at == '\n';) ++at;
    }
    const auto units = player::split_access_units(stream.data(), stream.size());
    uint32_t profile = 0, level = 0;
    if (units.empty() || units.size() != sums.size() ||
        !player::find_profile(stream.data(), stream.size(), profile, level))
        return stop(Status::Fail, "The bundled stream is damaged");

    player::Videodec2 decoder;
    uint32_t frames = 0, right = 0, damaged = 0;
    std::string layout;
    bool stopped = false;
    auto canvas = display_.canvas();
    const player::Rect area{0, 0, canvas.width(), canvas.height() - app::kPlayerBarHeight};
    canvas.rect(0, 0, canvas.width(), canvas.height(), 0);

    // Called in display order.
    const auto show = [&](const player::Videodec2::Frame& frame) {
        const uint32_t want = frames < sums.size() ? sums[frames] : 0;
        const uint32_t sum = checksum(frame.data, frame.pitch, frame.height);
        if (sum == want) ++right;
        else if (frames - right < 5)
            app::logf("decode: picture %u, time %lu: sum 0x%08X, expected 0x%08X", frames, frame.pts, sum,
                      want);
        if (frame.damaged) ++damaged;
        if (frames == 0) layout = format("%ux%u pitch %u", frame.width, frame.height, frame.pitch);
        ++frames;
        const player::Nv12Image image{frame.data, frame.data + size_t{frame.pitch} * frame.height,
                                      static_cast<int>(frame.pitch), kStreamWidth, kStreamHeight};
        player::draw_nv12(image, canvas.row(0), canvas.stride(),
                          player::fit(kStreamWidth, kStreamHeight, area.w, area.h));
        app::draw_player_bar(canvas, font_, uint64_t{frames} * 1000 / 30, kClipMs, false,
                             format("Videodec2, no sound  frame %u  identical to FFmpeg %u", frames, right));
        display_.present();
    };

    // One pass over the stream. Without `visible` it only measures the speed.
    size_t most_held = 0;
    const auto pass = [&](bool visible, uint32_t& decoded) {
        decoded = 0;
        player::FrameOrder order;
        std::vector<player::Videodec2::Frame> held(units.size() + 64);
        size_t announced = 0;
        for (size_t unit = 0;;) {
            if (visible) {
                pad_.poll();
                if (pad_.pressed() & ORBIS_PAD_BUTTON_CIRCLE) {
                    stopped = true;
                    return 0;
                }
            }
            for (; announced < units.size() && announced <= unit + player::FrameOrder::kLookAhead; ++announced)
                order.announce(times[announced]);
            const bool flushing = unit == units.size();
            player::Videodec2::Frame frame;
            const int rc = flushing ? decoder.flush(frame)
                                    : decoder.decode(units[unit].offset, units[unit].size, times[unit], frame);
            if (rc < 0) return rc;
            if (!flushing) ++unit;
            if (!frame.data) {
                if (flushing) return 0;
                continue;
            }
            if (frame.width < kStreamWidth || frame.height < kStreamHeight || decoded >= held.size()) return -1;
            held[decoded] = frame;
            order.add(frame.pts, static_cast<int>(decoded++));
            most_held = std::max(most_held, order.held());
            for (int id = 0; order.next(id);) {
                if (visible) show(held[static_cast<size_t>(id)]);
                decoder.release(held[static_cast<size_t>(id)]);
            }
        }
    };

    uint32_t decoded = 0, fast = 0;
    int rc = decoder.open(profile, level, stream);
    if (rc == 0) rc = pass(true, decoded);
    const uint32_t own_times = decoder.own_timestamps();
    const size_t memory = decoder.memory_bytes();
    double speed = 0;
    if (rc == 0 && !stopped) {
        rc = decoder.open(profile, level, stream);  // closes the first one
        const uint64_t start = sceKernelGetProcessTime();
        if (rc == 0) rc = pass(false, fast);
        speed = fast * 1e6 / static_cast<double>(sceKernelGetProcessTime() - start);
    }
    decoder.close();

    const bool pass_all = right == sums.size() && frames == right && damaged == 0 && fast == frames;
    if (rc < 0)
        lines = {format("%s failed 0x%08X at picture %u", *decoder.failed_step() ? decoder.failed_step() : "Layout",
                        static_cast<unsigned>(rc), frames)};
    else if (stopped)
        lines = {"Stopped: let it run to the end to finish the test"};
    else
        lines = {pass_all ? "Every picture is identical to FFmpeg's and in the right order"
                          : "Decoding runs, but pictures are missing, differ or are out of order"};
    lines.push_back(format("%u/%lu pictures, %u identical, %u marked damaged, %u timestamps from the decoder",
                           frames, sums.size(), right, damaged, own_times));
    lines.push_back(format("%s, full speed %.0f pictures/s, at most %lu held to sort, memory %lu MB",
                           layout.c_str(), speed, most_held, memory >> 20));
    finish(kDecode, rc < 0     ? Status::Fail
                    : stopped  ? Status::Incomplete
                    : pass_all ? Status::Pass
                               : Status::Fail);
}

void App::run_selected() {
    const Card card = static_cast<Card>(selected_);
    cards_[card].status = Status::Running;
    draw();
    switch (card) {
        case kTiming: run_timing(); break;
        case kReader: run_stream(card, "clip.mp4", kMp4PictureDelayUs); break;
        case kDecode: run_decode(); break;
        case kHls: run_stream(card, "hls/clip.m3u8", kHlsPictureDelayUs); break;
        case kRelayMp4: run_stream(card, "clip.mp4", kMp4PictureDelayUs); break;
        case kHttps: run_http(card, kCinemetaUrl); break;
        case kApi: run_http(card, kApiUrl); break;
        case kTls: run_tls(); break;
        case kJson: run_json(); break;
        case kController: run_controller(); break;
        case kVideo: run_video(); break;
    }
}

int App::run() {
    int rc = display_.init();
    if (rc < 0) {
        app::logf("display: %s failed 0x%08X", display_.failed_step(), static_cast<unsigned>(rc));
        return 1;
    }
    if (!read_file(kFontPath, font_data_) || !font_.load(font_data_))
        app::logf("font: cannot load %s", kFontPath);  // screens stay usable by colour only
    rc = pad_.init();
    if (rc < 0) {
        app::logf("pad: init failed 0x%08X", static_cast<unsigned>(rc));
        cards_[kController].lines = {format("init failed: 0x%08X", static_cast<unsigned>(rc))};
        cards_[kController].status = Status::Fail;
    }
    draw();
    sceSystemServiceHideSplashScreen();
    app::logf("ready");

    for (;;) {
        pad_.poll();
        const uint32_t pressed = pad_.pressed();
        const int count = static_cast<int>(cards_.size());
        if (pressed & ORBIS_PAD_BUTTON_OPTIONS) return 0;
        if (pressed & ORBIS_PAD_BUTTON_UP) selected_ = (selected_ + count - 1) % count;
        if (pressed & ORBIS_PAD_BUTTON_DOWN) selected_ = (selected_ + 1) % count;
        if (pressed & ORBIS_PAD_BUTTON_CROSS) run_selected();
        if (pressed & ORBIS_PAD_BUTTON_TRIANGLE)
            for (selected_ = 0; selected_ < kNewTests - 1; ++selected_) run_selected();
        if (pressed & ORBIS_PAD_BUTTON_TRIANGLE) run_selected();  // the last one stays selected
        draw();
    }
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    app::log_open();
    app::logf("Stremio PS4 M0.2 " APP_VERSION);
    auto application = std::make_unique<App>();
    const int rc = application->run();
    app::logf("exit %d", rc);
    // Returning from main shows a crash dialog; this closes the app normally.
    sceSystemServiceLoadExec("exit", nullptr);
    for (;;) sceKernelUsleep(1000000);
}
