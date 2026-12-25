// M0 feasibility build: runs each risky building block on the real console and
// shows what happened.
#include <orbis/Pad.h>
#include <orbis/SystemService.h>
#include <orbis/libkernel.h>

#include <cstdarg>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "app/log.h"
#include "app/m0_screen.h"
#include "input/pad_ps4.h"
#include "network/http_ps4.h"
#include "player/player_ps4.h"
#include "stremio/addons/manifest.h"
#include "ui/display_ps4.h"

namespace {

using app::Status;

constexpr char kCinemetaUrl[] = "https://v3-cinemeta.strem.io/manifest.json";
constexpr char kApiUrl[] = "https://api.strem.io/";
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
    enum Card { kHttps, kApi, kJson, kController, kVideo };

    void draw() {
        auto canvas = display_.canvas();
        app::draw_home(canvas, font_, cards_, selected_, app::log_path());
        display_.present();
    }
    void finish(Card card, bool pass) {
        cards_[card].status = pass ? Status::Pass : Status::Fail;
        app::logf("== %s: %s", cards_[card].title.c_str(), pass ? "PASS" : "FAIL");
        for (const auto& line : cards_[card].lines) app::logf("   %s", line.c_str());
    }
    void run_selected();
    void run_http(Card card, const char* url);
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
    int selected_ = 0;
    std::vector<app::TestCard> cards_{
        {"HTTPS: Cinemeta add-on", Status::Idle, {kCinemetaUrl}},
        {"HTTPS: Stremio account API", Status::Idle, {kApiUrl}},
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
        lines.push_back(format("%s failed: 0x%08X after %u ms", r.step,
                               static_cast<unsigned>(r.error), r.milliseconds));
        if (r.ssl_error || r.ssl_detail)
            lines.push_back(format("TLS error 0x%08X, detail 0x%08X",
                                   static_cast<unsigned>(r.ssl_error), r.ssl_detail));
    }
    // For the API any answer proves the TLS connection; the root has no page.
    finish(card, r.ok && (card == kApi || r.status == 200));
}

void App::run_json() {
    auto& lines = cards_[kJson].lines;
    lines.clear();
    bool pass = true;
    const auto check = [&](const char* label, const std::string& text) {
        stremio::Manifest m;
        std::string error;
        if (stremio::parse_manifest(text, m, error)) {
            lines.push_back(format("%s: %s %s, %lu resources, %lu catalogs", label, m.name.c_str(),
                                   m.version.c_str(), static_cast<unsigned long>(m.resources.size()),
                                   static_cast<unsigned long>(m.catalogs.size())));
        } else {
            lines.push_back(format("%s: %s", label, error.c_str()));
            pass = false;
        }
    };
    std::vector<uint8_t> file;
    if (read_file(kManifestPath, file)) {
        check("Bundled", std::string(file.begin(), file.end()));
    } else {
        lines.push_back(format("cannot read %s", kManifestPath));
        pass = false;
    }
    if (downloaded_manifest_.empty()) lines.push_back("Downloaded: not tested, run HTTPS first");
    else check("Downloaded", downloaded_manifest_);
    finish(kJson, pass);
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
            finish(kController, true);
            return;
        }
        lines = {"Press: " + missing, "Options stops the test"};
        draw();  // waits for vsync
        pad_.poll();
        if (pad_.pressed() & ORBIS_PAD_BUTTON_OPTIONS) {
            lines = {"Stopped. Not seen: " + missing};
            finish(kController, false);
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
    bool first = true, stopped = false;
    auto canvas = display_.canvas();
    const player::Rect area{0, 0, canvas.width(), canvas.height() - app::kPlayerBarHeight};

    while (player_.state() == State::Opening || player_.state() == State::Playing) {
        pad_.poll();
        const uint32_t pressed = pad_.pressed();
        bool redraw = false;
        if (pressed & ORBIS_PAD_BUTTON_CIRCLE) {
            stopped = true;
            break;
        }
        if (pressed & ORBIS_PAD_BUTTON_CROSS) {
            player_.set_paused(!player_.paused());
            redraw = true;
        }
        const uint64_t position = player_.position_ms();
        if (pressed & ORBIS_PAD_BUTTON_LEFT) player_.seek(position > 5000 ? position - 5000 : 0);
        if ((pressed & ORBIS_PAD_BUTTON_RIGHT) && position + 5000 < player_.duration_ms())
            player_.seek(position + 5000);

        player::Nv12Image image;
        if (player_.update(image)) {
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
                             format("%ux%u  frame %u  audio %u  convert %.1f ms", s.width, s.height,
                                    s.video_frames, s.audio_blocks,
                                    drawn ? static_cast<double>(convert_us) / drawn / 1000 : 0.0));
        const uint64_t start = sceKernelGetProcessTime();
        display_.present();
        present_us += sceKernelGetProcessTime() - start;
    }

    const bool failed = player_.state() == State::Failed;
    const auto s = player_.stats();
    player_.close();

    lines = {format("%s: %u video frames %ux%u, %u audio blocks, %u audio errors",
                    failed ? player_.error().c_str() : stopped ? "Stopped" : "Played to the end",
                    s.video_frames, s.width, s.height, s.audio_blocks, s.audio_errors),
             format("convert %.1f ms, present %.1f ms per frame, memory %lu MB, warning 0x%08X",
                    drawn ? static_cast<double>(convert_us) / drawn / 1000 : 0.0,
                    drawn ? static_cast<double>(present_us) / drawn / 1000 : 0.0,
                    static_cast<unsigned long>(s.heap_peak >> 20), static_cast<unsigned>(s.warning)),
             "Also confirm by eye and ear: right colours, smooth motion, beep and flash together"};
    if (s.heap_failures)
        app::logf("player: %lu allocation(s) failed", static_cast<unsigned long>(s.heap_failures));
    finish(kVideo, !failed && s.video_frames >= 60 && s.audio_blocks > 0 && s.audio_errors == 0);
}

void App::run_selected() {
    const Card card = static_cast<Card>(selected_);
    cards_[card].status = Status::Running;
    draw();
    switch (card) {
        case kHttps: run_http(card, kCinemetaUrl); break;
        case kApi: run_http(card, kApiUrl); break;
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
