// M0 feasibility build: runs each risky building block on the real console and
// shows what happened.
#include <orbis/Pad.h>
#include <orbis/SystemService.h>
#include <orbis/libkernel.h>

#include <cstdarg>
#include <cstdio>
#include <ctime>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "app/log.h"
#include "app/m0_screen.h"
#include "input/pad_ps4.h"
#include "network/http_ps4.h"
#include "player/player_ps4.h"
#include "player/run_check.h"
#include "player/videodec2_probe_ps4.h"
#include "stremio/addons/manifest.h"
#include "ui/display_ps4.h"

namespace {

using app::Status;

constexpr char kCinemetaUrl[] = "https://v3-cinemeta.strem.io/manifest.json";
constexpr char kApiUrl[] = "https://api.strem.io/";
// Public test hosts whose certificates must be refused.
constexpr struct { const char* url; const char* fault; } kBadHosts[] = {
    {"https://self-signed.badssl.com/", "self-signed"},
    {"https://untrusted-root.badssl.com/", "unknown CA"},
    {"https://wrong.host.badssl.com/", "wrong host"},
    {"https://expired.badssl.com/", "expired"},
};
// What scripts/make-test-clip.sh produces: 20 s, 30 fps, 48 kHz.
constexpr uint64_t kClipMs = 20 * 1000;
// The clip's timestamps start at 66.7 ms for video (B-frames) and 21.3 ms for
// sound (encoder delay). Its edit list corrects that, but AvPlayer ignores it, so
// equal timestamps mean a picture this much too late.
constexpr int64_t kClipPictureDelayUs = 66667 - 21333;
constexpr uint32_t kClipFrames = 20 * 30, kClipAudioBlocks = 20 * 48000 / 1024;
constexpr char kVideoPath[] = "/app0/assets/m0/test.mp4";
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

class App {
public:
    int run();

private:
    enum Card { kHttps, kApi, kTls, kJson, kController, kVideo };

    void draw() {
        auto canvas = display_.canvas();
        app::draw_home(canvas, font_, cards_, selected_, app::log_path(), videodec2_);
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
    void run_video();

    ui::Display display_;
    ui::Font font_;
    std::vector<uint8_t> font_data_;
    input::Pad pad_;
    network::HttpClient http_;
    player::Player player_;
    std::string downloaded_manifest_;
    std::string videodec2_ = "Videodec2: checked after a full video run";
    bool videodec2_checked_ = false;
    int selected_ = 0;
    std::vector<app::TestCard> cards_{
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

void App::run_video() {
    using State = player::Player::State;
    auto& lines = cards_[kVideo].lines;
    player_.open(kVideoPath);

    uint64_t convert_us = 0, present_us = 0;
    uint32_t drawn = 0;
    bool first = true;
    player::Run run;
    run.length_ms = kClipMs;
    run.expected_frames = kClipFrames;
    run.expected_audio_blocks = kClipAudioBlocks;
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
            redraw = true;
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
            if (first) canvas.rect(0, 0, canvas.width(), canvas.height(), 0);
            first = false;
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
        if (player_.sync_offset(offset)) run.sync.add(offset + kClipPictureDelayUs);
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
    run.last_frame_ms = player_.position_ms();
    run.unfreed_bytes = s.heap_live;
    run.stop_result = s.stop_result;
    run.close_result = s.close_result;

    std::vector<std::string> problems;
    const player::Verdict verdict = player::judge(run, problems);
    std::string summary;
    for (const auto& p : problems) summary += (summary.empty() ? "" : "; ") + p;
    if (summary.empty())
        summary = verdict == player::Verdict::Pass
                      ? "Measurements are good. Confirm by eye and ear: colours, motion, beep with flash"
                      : "Stopped, paused or seeked: play it once untouched to finish the test";
    lines = {summary,
             format("%u/%u frames %ux%u, %u/%u audio blocks, sync worst %+.0f ms, longest gap %lu ms",
                    run.frames, run.expected_frames, s.width, s.height, run.audio_blocks,
                    run.expected_audio_blocks, run.sync.worst_ms(),
                    static_cast<unsigned long>(run.longest_gap_us / 1000)),
             format("convert %.1f ms, present %.1f ms, memory peak %.1f MB, not freed %.1f MB, "
                    "warning 0x%08X",
                    drawn ? static_cast<double>(convert_us) / drawn / 1000 : 0.0,
                    drawn ? static_cast<double>(present_us) / drawn / 1000 : 0.0,
                    static_cast<double>(s.heap_peak) / (1 << 20),
                    static_cast<double>(s.heap_live) / (1 << 20), static_cast<unsigned>(s.warning))};
    finish(kVideo, verdict == player::Verdict::Pass   ? Status::Pass
                   : verdict == player::Verdict::Fail ? Status::Fail
                                                      : Status::Incomplete);
    // Last, with the result above already in the log: loading another decoder
    // must not be able to influence the AvPlayer test.
    if (verdict != player::Verdict::Incomplete && !videodec2_checked_) {
        videodec2_checked_ = true;
        videodec2_ = "Videodec2: checking...";
        draw();
        videodec2_ = player::probe_videodec2();
    }
}

void App::run_selected() {
    const Card card = static_cast<Card>(selected_);
    cards_[card].status = Status::Running;
    draw();
    switch (card) {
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
        draw();
    }
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    app::log_open();
    app::logf("Stremio PS4 M0 " APP_VERSION);
    auto application = std::make_unique<App>();
    const int rc = application->run();
    app::logf("exit %d", rc);
    // Returning from main shows a crash dialog; this closes the app normally.
    sceSystemServiceLoadExec("exit", nullptr);
    for (;;) sceKernelUsleep(1000000);
}
