// Runs each risky building block on the real console and shows what happened.
#include "app/test_screen_ps4.h"

#include <orbis/Pad.h>
#include <orbis/SystemService.h>
#include <orbis/libkernel.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include "app/log.h"
#include "app/m0_screen.h"
#include "app/player_view.h"
#include "input/keyboard_ps4.h"
#include "input/pad_ps4.h"
#include "network/http_ps4.h"
#include "network/network_io_ps4.h"
#include "network/remote_file_ps4.h"
#include "network/timing_ps4.h"
#include "network/tracker_web_ps4.h"
#include "player/converter_ps4.h"
#include "player/engine_ps4.h"
#include "player/local_io_ps4.h"
#include "player/run_check.h"
#include "platform/memory_ps4.h"
#include "player/subtitles.h"
#include "server/capacity.h"
#include "server/direct_io.h"
#include "server/local_server.h"
#include "server/piece_buffer.h"
#include "server/pretend_swarm.h"
#include "stremio/addons/manifest.h"
#include "torrent/heavy_check.h"
#include "torrent/link.h"
#include "torrent/pretend_seeder.h"
#include "torrent/torrent.h"
#include "ui/display_ps4.h"

namespace {

using app::Status;

constexpr char kCinemetaUrl[] = "https://v3-cinemeta.strem.io/manifest.json";
constexpr char kApiUrl[] = "https://api.strem.io/";
// The clips in testdata/, at the commit that added the last one, from two servers.
#define MEDIA_COMMIT "383f3433f0871c31add0584ae00bc16e5b037604"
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
// What scripts/make-network-clips.sh and make-tracks-clip.sh produce: 20 s, 30 fps, 48 kHz.
constexpr uint64_t kClipMs = 20 * 1000;
constexpr uint32_t kClipFrames = 20 * 30, kClipAudioBlocks = 20 * 48000 / 1024;
constexpr char kManifestPath[] = "/app0/assets/m0/manifest.json";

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

class Tests {
public:
    Tests(ui::Display& display, const ui::Font& font, input::Pad& pad, network::HttpClient& http)
        : display_(display), font_(font), pad_(pad), http_(http) {}
    void run(const std::string& crash_report);

private:
    enum Card { kServer, kPieces, kTorrent, kHeavy, kSintel, kDeep, kPace, kTracks, kKeyboard, kFull, kHls, kSeek, kTiming, kSpeed, kMkv, kHttps, kApi, kTls, kJson, kController, kCrash };
    struct Seek { uint64_t at_ms, to_ms; };
    struct Choice { uint64_t at_ms; int audio, subtitles; };
    struct Playback {
        std::vector<Seek> seeks;         // in: jumps to make on the way
        std::vector<Choice> choices;     // in: changes of the tracks
        // in: whether `text` is right for a picture at `ms`
        bool (*subtitle_ok)(const player::Engine& player, uint64_t ms, const std::string& text) = nullptr;
        uint32_t subtitles_right = 0, subtitles_wrong = 0;  // pictures with a text, pictures with a wrong one
        std::string first_wrong;
        // in: changes of the speed; out: how fast the film really went after each, percent
        struct Pace { uint64_t at_ms; int percent; double measured; };
        std::vector<Pace> paces;
        size_t then_after = 0;           // in: once so many jumps are done and
        uint64_t then_ms = 0;            // the film is here,
        std::function<void()> then;      // this is called
        uint64_t stop_ms = 0;            // in: stop here after the last jump
        // in: the line gives little more than the film needs. The first picture after a jump
        // is shown at once and may then wait for the next piece: that is told apart from gaps.
        bool slow_line = false;
        uint64_t settle_us = 0;          // the longest such wait
        uint32_t first_picture_ms = 0;
        double convert_ms = 0, present_ms = 0;
        size_t seeks_done = 0;
        uint32_t slowest_seek_ms = 0;
        int64_t worst_landing_ms = 0;  // first picture after a jump, compared with its target
        size_t least_memory = 0;       // free while it played, bytes
        player::VideoPlayer::Stats stats;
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
    void report_video(Card card, const player::Run& run, const Playback& playback, const std::string& third_line);
    std::string play_stream(const char* server, const char* file, player::Run& run, Playback& playback);
    void run_stream(Card card, const char* file);
    void run_seek();
    void run_pace();
    void run_server();
    void run_pieces();
    bool open_torrent(Card card, torrent::Torrent& engine, std::string& problem);
    void run_torrent();
    void run_heavy();
    void run_sintel();
    std::string check_server(server::LocalServer& local, const std::string& film, player::ByteSource& file, std::string& numbers);
    static std::string seek_problem(const player::Run& run, const Playback& playback);
    void run_deep();
    void run_tracks();
    void run_keyboard();
    void run_speed();
    void run_timing();

    ui::Display& display_;
    const ui::Font& font_;
    input::Pad& pad_;
    network::HttpClient& http_;
    player::Engine player_;
    player::Converter converter_;
    std::vector<player::Cue> next_cues_;  // for the next file played
    std::string downloaded_manifest_;
    std::string note_ = APP_VERSION;
    bool timed_before_ = false;
    int selected_ = 0;
    std::vector<app::TestCard> cards_{
        {"Server inside the console", Status::Idle, {"No computer: requests, many connections, then a film from 127.0.0.1 with jumps, 20 s"}},
        {"Server with little memory and a bad network", Status::Idle, {"The bad network is only played: slow, broken pieces, 4 s without any. The film must wait and go on"}},
        {"Torrent, without the internet", Status::Idle, {"Our engine and five who share the clip, all in here: one is slow, one lies, one leaves"}},
        {"Torrent as heavy as 1080p, without the internet", Status::Idle, {"12 Mbit/s from sixteen who share, 64 MB of memory, no picture. About 25 s"}},
        {"Torrent from the internet: Sintel", Status::Idle, {"A free film (Creative Commons, Blender). Needs about 30 MB; one minute, with a jump"}},
        {"HEVC 10-bit 1080p with sound, from the PKG", Status::Idle, {"No network: one beep and one flash every second"}},
        {"Speeds 2x and 0.5x, from the PKG", Status::Idle, {"Usual, twice as fast, half as fast, usual. The beeps must keep their pitch"}},
        {"Sound tracks and subtitles, from the PKG", Status::Idle, {"Changes both by itself: high beeps first, low beeps after 9 s"}},
        {"Keyboard of the console", Status::Idle, {"Type something and confirm"}},
        {"HEVC 1080p over HTTPS, our player", Status::Idle, {"5 Mbit/s MKV: one beep and one flash every second"}},
        {"HLS over HTTPS, our player", Status::Idle, {"Five parts, H.264 + AAC: one beep and one flash every second"}},
        {"MP4 over HTTPS, our player: seeking", Status::Idle, {"Jumps by itself to 12.5, 5 and 17 s; sound and picture must stay together"}},
        {"Network: where the time goes", Status::Idle, {"Name lookup, connection and request, each twice"}},
        {"Network: download speed", Status::Idle, {"One connection, then four and eight at the same time"}},
        {"MKV over HTTPS, our player", Status::Idle, {"The same pictures with E-AC-3 5.1 sound, mixed down to stereo"}},
        {"HTTPS: Cinemeta add-on", Status::Idle, {kCinemetaUrl}},
        {"HTTPS: Stremio account API", Status::Idle, {kApiUrl}},
        {"TLS: refuses bad certificates", Status::Idle, {"Self-signed, unknown CA, wrong host and expired must all be refused"}},
        {"JSON: add-on manifest", Status::Idle, {"Parses the bundled manifest and the downloaded one"}},
        {"DualShock 4", Status::Idle, {"Press all direction and shape buttons"}},
        {"Crash report", Status::Idle, {"Cross ends the app with an error ON PURPOSE. Start it again: the report must be here"}},
    };
};

void Tests::run_http(Card card, const char* url) {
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
            std::snprintf(date, sizeof date, "%04d-%02d-%02d %02d:%02d", utc->tm_year + 1900, utc->tm_mon + 1,
                          utc->tm_mday, utc->tm_hour, utc->tm_min);
        // A wrong clock makes valid certificates look expired.
        lines.push_back(format("%s after %u ms, console clock %s UTC", r.step, r.milliseconds, date));
    }
    // For the API any answer proves the TLS connection; the root has no page.
    finish(card, r.ok && (card == kApi || r.status == 200) ? Status::Pass : Status::Fail);
}

// Refusing bad certificates only means something if good ones are accepted, and
// only when the certificate is the reason: a timeout proves nothing.
void Tests::run_tls() {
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

void Tests::run_json() {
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

void Tests::run_controller() {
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
void Tests::play(const player::Source& source, player::Run& run, Playback& result) {
    player::Engine& player = player_;
    using State = player::VideoPlayer::State;
    const uint64_t opened_at = sceKernelGetProcessTime();
    player.set_subtitles(std::move(next_cues_));
    next_cues_.clear();
    player.open(source);

    uint64_t convert_us = 0, present_us = 0;
    uint32_t drawn = 0;
    uint64_t jumped_at = 0;
    uint64_t shown_at = 0;
    size_t choices_done = 0;
    std::string subtitle;
    player::Rect rect{};
    auto canvas = display_.canvas();
    const player::Rect area{0, 0, canvas.width(), canvas.height() - app::kPlayerBarHeight};

    uint64_t awake_at = 0;
    int since_jump = 0;  // pictures since the start or the last jump
    size_t paces_done = 0;
    uint64_t pace_from_us = 0, pace_from_ms = 0;
    while (player.state() == State::Opening || player.state() == State::Playing) {
        // Without button presses the console would dim the screen and go to sleep.
        if (const uint64_t now = sceKernelGetProcessTime(); now - awake_at > 1000 * 1000) {
            awake_at = now;
            sceSystemServicePowerTick();
            const size_t left = platform::free_memory().application;
            result.least_memory = result.least_memory ? std::min(result.least_memory, left) : left;
        }
        pad_.poll();
        const uint32_t pressed = pad_.pressed();
        bool redraw = false;
        if (pressed & ORBIS_PAD_BUTTON_CIRCLE) {
            run.interrupted = true;
            break;
        }
        if (pressed & ORBIS_PAD_BUTTON_CROSS) {
            player.set_paused(!player.paused());
            run.interrupted = true;
            redraw = drawn > 0;
        }
        const uint64_t position = player.position_ms();
        if (!jumped_at && result.seeks_done < result.seeks.size() &&
            position >= result.seeks[result.seeks_done].at_ms && drawn > 0) {
            jumped_at = sceKernelGetProcessTime();
            shown_at = 0;  // the jump is not a gap
            player.seek(result.seeks[result.seeks_done].to_ms);
        } else if (!jumped_at && !result.seeks.empty() && result.seeks_done == result.seeks.size() &&
                   position >= result.stop_ms) {
            break;
        }
        if (result.then && !jumped_at && drawn > 0 && result.seeks_done == result.then_after && position >= result.then_ms) {
            result.then();
            result.then = nullptr;
        }
        if (paces_done < result.paces.size() && position >= result.paces[paces_done].at_ms && drawn > 0) {
            player.set_speed(result.paces[paces_done++].percent);
            pace_from_us = 0;
        }
        if (choices_done < result.choices.size() && position >= result.choices[choices_done].at_ms && drawn > 0) {
            const Choice& c = result.choices[choices_done++];
            player.select_tracks(c.audio, c.subtitles);
        }
        if (pressed & (ORBIS_PAD_BUTTON_SQUARE | ORBIS_PAD_BUTTON_TRIANGLE)) {
            const auto next = [](const std::vector<player::Track>& tracks, int from, bool none) {
                for (int n = from + 1; n < static_cast<int>(tracks.size()); ++n)
                    if (tracks[static_cast<size_t>(n)].supported) return n;
                if (none) return -1;
                for (int n = 0; n < from; ++n)
                    if (tracks[static_cast<size_t>(n)].supported) return n;
                return from;
            };
            run.interrupted = true;
            const bool sound = pressed & ORBIS_PAD_BUTTON_SQUARE;
            player.select_tracks(sound ? next(player.info().audio, player.audio_track(), false) : player.audio_track(),
                                 sound ? player.subtitle_track() : next(player.info().subtitles, player.subtitle_track(), true));
        }
        if (pressed & (ORBIS_PAD_BUTTON_LEFT | ORBIS_PAD_BUTTON_RIGHT)) run.interrupted = true;
        if (pressed & ORBIS_PAD_BUTTON_LEFT) player.seek(position > 5000 ? position - 5000 : 0);
        if ((pressed & ORBIS_PAD_BUTTON_RIGHT) && position + 5000 < player.duration_ms())
            player.seek(position + 5000);

        player::Nv12Image image;
        const bool new_frame = player.update(image);
        if (new_frame) {
            // From half a second after the change on.
            if (paces_done > 0) {
                auto& pace = result.paces[paces_done - 1];
                const uint64_t now = sceKernelGetProcessTime(), at = player.position_ms();
                if (at >= pace.at_ms + 500 && !pace_from_us) pace_from_us = now, pace_from_ms = at;
                else if (pace_from_us && now > pace_from_us) pace.measured = static_cast<double>(at - pace_from_ms) * 1e5 / static_cast<double>(now - pace_from_us);
            }
            if (jumped_at) {
                const auto wait = static_cast<uint32_t>((sceKernelGetProcessTime() - jumped_at) / 1000);
                const int64_t landing = static_cast<int64_t>(player.position_ms()) -
                                        static_cast<int64_t>(result.seeks[result.seeks_done].to_ms);
                app::logf("seek: first picture at %lu ms, %+ld ms from the target, after %u ms",
                          player.position_ms(), landing, wait);
                result.slowest_seek_ms = std::max(result.slowest_seek_ms, wait);
                if (std::llabs(landing) > std::llabs(result.worst_landing_ms)) result.worst_landing_ms = landing;
                ++result.seeks_done;
                jumped_at = 0;
                since_jump = 0;
            }
            const uint64_t start = sceKernelGetProcessTime();
            if (drawn == 0) {
                result.first_picture_ms = static_cast<uint32_t>((start - opened_at) / 1000);
                canvas.rect(0, 0, canvas.width(), canvas.height(), 0);
            }
            rect = player::fit(image.width, image.height, area.w, area.h);
            converter_.draw(image, canvas.row(0), canvas.stride(), rect);
            convert_us += sceKernelGetProcessTime() - start;
            subtitle = player.subtitle();
            if (!subtitle.empty()) app::draw_subtitle(canvas, font_, subtitle, rect.x, rect.y, rect.w, rect.h);
            if (result.subtitle_ok) {
                if (!result.subtitle_ok(player, player.position_ms(), subtitle)) {
                    if (result.subtitles_wrong++ == 0)
                        result.first_wrong = format("at %lu ms: '%s'", player.position_ms(), subtitle.c_str());
                } else if (!subtitle.empty()) {
                    ++result.subtitles_right;
                }
            }
            ++drawn;
            redraw = true;
        }
        if (!redraw) {
            sceKernelUsleep(1000);
            continue;
        }
        const auto s = player.stats();
        app::draw_player_bar(canvas, font_, player.position_ms(), player.duration_ms(),
                             player.paused(),
                             format("sound %d  subtitles %d  %ux%u  frame %u  sync %+.0f ms  convert %.1f ms",
                                    player.audio_track() + 1, player.subtitle_track() + 1, s.width, s.height, s.video_frames,
                                    run.sync.smoothed_ms(),
                                    drawn ? static_cast<double>(convert_us) / drawn / 1000 : 0.0));
        const uint64_t start = sceKernelGetProcessTime();
        display_.present();
        const uint64_t now = sceKernelGetProcessTime();
        present_us += now - start;
        if (!new_frame) continue;
        uint64_t& longest = result.slow_line && since_jump < 3 ? result.settle_us : run.longest_gap_us;
        if (shown_at) longest = std::max(longest, now - shown_at);
        ++since_jump;
        shown_at = now;
        int64_t offset = 0;
        if (player.sync_offset(offset)) run.sync.add(offset);
    }

    run.finished = player.state() == State::Finished;
    if (player.state() == State::Failed) run.error = player.error();
    player.close();  // first: closing can fail too, and settles the memory counters
    const auto s = result.stats = player.stats();
    run.frames = s.video_frames;
    run.audio_blocks = s.audio_blocks;
    run.audio_errors = s.audio_errors;
    run.first_frame_ms = s.first_frame_ms;
    run.last_frame_ms = player.position_ms();
    result.convert_ms = drawn ? static_cast<double>(convert_us) / drawn / 1000 : 0;
    result.present_ms = drawn ? static_cast<double>(present_us) / drawn / 1000 : 0;
}

void Tests::report_video(Card card, const player::Run& run, const Playback& playback,
                       const std::string& third_line) {
    const auto& s = playback.stats;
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

player::Run Tests::clip_run() {
    player::Run run;
    run.length_ms = kClipMs;
    run.expected_frames = kClipFrames;
    run.expected_audio_blocks = kClipAudioBlocks;
    return run;
}

// Plays a clip from the network once and describes how the network did.
std::string Tests::play_stream(const char* server, const char* file, player::Run& run,
                             Playback& playback) {
    const std::string url = std::string(server) + file;
    const auto describe_failure = [&](const network::HttpResult& e) {
        return format("%s: %s, HTTP %d, %s", e.step, network::cause_text(e.cause()), e.status, describe(e).c_str());
    };
    if (const int rc = http_.init(); rc < 0) {
        run.error = format("%s failed 0x%08X", http_.failed_step(), static_cast<unsigned>(rc));
        return "";
    }
    network::NetworkIo io(http_);
    player::Source source;
    source.path = url;
    source.io = &io;
    source.open_timeout_ms = 30000;
    play(source, run, playback);
    const auto net = io.stats();
    const auto& e = io.last_error();
    if (*e.step || e.status) {
        app::logf("stream: last failed request: %s", describe_failure(e).c_str());
        if (!run.error.empty()) run.error += ", " + describe_failure(e);
    }
    app::logf("stream: %s: %u frames, error '%s'", url.c_str(), run.frames, run.error.c_str());
    return format("first picture after %u ms, %u requests (%u failed), %.1f MB, slowest %u ms, convert %.1f ms, "
                  "%u dropped, %u stalls",
                  playback.first_picture_ms, net.requests, net.failures,
                  static_cast<double>(net.bytes) / (1 << 20), net.slowest_ms, playback.convert_ms,
                  playback.stats.dropped_frames, playback.stats.stalls);
}

// Tries the second server only while no picture has appeared, so that one
// unsuitable server does not decide the question.
void Tests::run_stream(Card card, const char* file) {
    std::string failures;
    for (const char* server : {kMediaServer, kMediaServer2}) {
        cards_[card].lines = {"Opening, Circle stops"};
        draw();
        player::Run run = clip_run();
        Playback playback;
        const std::string network = play_stream(server, file, run, playback);
        if (run.frames > 0 || run.interrupted) {
            report_video(card, run, playback, network);
            return;
        }
        failures += (failures.empty() ? "" : " | ") + (run.error.empty() ? "no picture" : run.error);
    }
    cards_[card].lines = {"No picture from either server", failures};
    finish(card, Status::Fail);
}

std::string Tests::seek_problem(const player::Run& run, const Playback& playback) {
    if (!run.error.empty()) return run.error;
    if (playback.seeks_done < playback.seeks.size()) return "not all jumps were made";
    if (std::llabs(playback.worst_landing_ms) > 50) return "a jump landed in the wrong place";
    if (run.sync.samples() < 200 || std::fabs(run.sync.worst_ms()) > 100) return "sound and picture are apart";
    if (run.longest_gap_us > 200000 || run.audio_errors > 0) return "playback was not smooth";
    return "";
}

// What a player asks of a server. Returns what is wrong, "" for nothing. Every step is
// in the log before it begins: should one never end, the log tells which.
std::string Tests::check_server(server::LocalServer& local, const std::string& film, player::ByteSource& file,
                                std::string& numbers) {
    const uint64_t size = file.size();
    std::vector<uint8_t> whole(size);
    if (file.read(0, whole.data(), static_cast<uint32_t>(size)) != static_cast<int32_t>(size)) return "the clip cannot be read";
    const auto failed = [](const char* what, const network::HttpResult& r) {
        return format("%s: HTTP %d, %s, %s", what, r.status, r.step, describe(r).c_str());
    };

    app::logf("server: /health");
    const auto health = http_.get(local.address() + "/health");
    app::logf("server: /health -> %d %s", health.status, health.body.c_str());
    if (health.status != 200) return failed("/health", health);
    app::logf("server: the whole film");
    const auto all = http_.get(film, 16 * 1024 * 1024);
    if (all.status != 200 || all.body.size() != size || std::memcmp(all.body.data(), whole.data(), size) != 0)
        return failed("HTTP 200", all);

    app::logf("server: parts");
    network::RangeConnection connection(http_);
    connection.open(film);
    std::vector<uint8_t> part(1024 * 1024);
    int parts = 0;
    uint32_t slowest_ms = 0;
    for (const uint64_t first : {uint64_t{0}, size / 2, uint64_t{1}, size - 1, size - part.size(), size / 3}) {
        const uint64_t last = std::min(first + part.size(), size) - 1;
        uint32_t received = 0;
        uint64_t total = 0;
        const auto r = connection.get(first, last, part.data(), received, total);
        if (!r.ok || total != size || received != last - first + 1 || std::memcmp(part.data(), whole.data() + first, received) != 0)
            return failed("HTTP 206", r);
        slowest_ms = std::max(slowest_ms, r.milliseconds);
        ++parts;
    }

    app::logf("server: a reader that hangs up");
    uint64_t total = 0;
    uint32_t received = 0;
    const auto broken = connection.begin(0, size - 1, total);
    if (broken.ok) connection.read(part.data(), 1000, received);
    connection.end();
    connection.close();
    const auto after = http_.get(local.address() + "/health");
    if (!broken.ok || after.status != 200) return failed("after a reader hung up", broken.ok ? after : broken);

    app::logf("server: speed");
    const network::Speed speed = network::measure_speed(http_, film, 4);
    if (speed.failures) return "four readers at the same time failed";

    app::logf("server: closed for the network");
    const uint32_t own = server::network_address();
    const bool reachable = own != 0 && own != 0x7F000001 && server::is_open(own, local.port());
    app::logf("server: %s", own == 0 ? "no address in the network" : reachable ? "REACHABLE from the network" : "not reachable from the network");
    if (reachable) return "the server can be reached from the network, it must not be";

    app::logf("server: starting again");
    for (int i = 0; i < 5; ++i) {
        server::LocalServer other;
        if (!other.start()) return format("start %d: %s 0x%08X", i + 2, other.failed_step(), static_cast<unsigned>(other.error()));
        const auto r = http_.get(other.address() + "/health");
        if (r.status != 200) return failed("after starting again", r);
    }
    numbers = format("%d parts right, slowest %u ms, %.0f Mbit/s", parts, slowest_ms,
                     speed.milliseconds ? static_cast<double>(speed.bytes) * 8 / 1000 / speed.milliseconds : 0.0);
    return "";
}

// Whether the console can be its own streaming server.
void Tests::run_server() {
    auto& lines = cards_[kServer].lines;
    const auto fail = [&](const std::string& part, const std::string& problem) {
        lines = {part + ": " + problem};
        finish(kServer, Status::Fail);
    };
    lines = {"Requests..."};
    draw();
    const auto before = platform::free_memory();
    if (const int rc = http_.init(); rc < 0) return fail("Network", format("%s 0x%08X", http_.failed_step(), static_cast<unsigned>(rc)));
    std::shared_ptr<player::ByteSource> file = player::LocalIo().open("/app0/assets/m0/tracks.mkv");
    if (!file) return fail("Clip", "not in the PKG");
    server::LocalServer local;
    if (!local.start()) return fail("Start", format("%s 0x%08X", local.failed_step(), static_cast<unsigned>(local.error())));
    const std::string film = local.add(file);
    app::logf("server: ready at %s", film.c_str());
    std::string numbers;
    if (const std::string problem = check_server(local, film, *file, numbers); !problem.empty()) return fail("Requests", problem);
    app::logf("server: %s", numbers.c_str());

    lines = {"Many connections..."};
    draw();
    const server::Capacity c = server::measure_capacity(100);
    const std::string many = format("%d of %d connections at once, %d right, %s, UDP %s%s%s", c.connections, c.asked, c.answered,
                                    c.no_waiting ? "no waiting" : "WAITS", c.datagrams ? "works" : "FAILS",
                                    c.stopped_by.empty() ? "" : ", stopped by ", c.stopped_by.c_str());
    app::logf("server: %s, %u ms", many.c_str(), c.milliseconds);

    player::Run run = clip_run();
    Playback playback;
    playback.seeks = {{3000, 12500}, {15500, 5000}, {8000, 17000}};
    playback.stop_ms = 19000;
    network::NetworkIo io(http_, local.address());
    player::Source source;
    source.path = film;
    source.io = &io;
    source.open_timeout_ms = 30000;
    play(source, run, playback);
    const std::string problem = seek_problem(run, playback);
    const auto s = local.stats();
    const auto& e = io.last_error();
    if (*e.step || e.status) app::logf("server: last failed request: %s, HTTP %d, %s", e.step, e.status, describe(e).c_str());
    app::logf("server: %u requests, %u refused, %.1f MB sent", s.requests, s.refused, static_cast<double>(s.sent) / (1 << 20));
    app::logf("server: free memory before %lu MB, least while playing %lu MB", before.application >> 20, playback.least_memory >> 20);
    // The film decides. The connections only say what a torrent engine could count on.
    lines = {run.interrupted    ? "Stopped or used by hand: let it run to the end to finish the test"
             : !problem.empty() ? "Film: " + problem
                                : "Works without a computer. Confirm by eye and ear: beep with flash after every jump",
             format("%s; %lu/%lu jumps, slowest %u ms, first picture %u ms, gap %lu ms, %lu MB free", numbers.c_str(), playback.seeks_done,
                    playback.seeks.size(), playback.slowest_seek_ms, playback.first_picture_ms, run.longest_gap_us / 1000,
                    playback.least_memory >> 20),
             many};
    finish(kServer, run.interrupted ? Status::Incomplete : problem.empty() ? Status::Pass : Status::Fail);
}

// As a torrent would come: in pieces, some of them broken, through less memory than the
// film needs, and with a time without a network. No real network takes part.
void Tests::run_pieces() {
    constexpr uint32_t kPiece = 256 * 1024, kPlaces = 10, kCutMs = 4000;
    auto& lines = cards_[kPieces].lines;
    const auto fail = [&](const std::string& part, const std::string& problem) {
        lines = {part + ": " + problem};
        finish(kPieces, Status::Fail);
    };
    lines = {"Comparing..."};
    draw();
    if (const int rc = http_.init(); rc < 0) return fail("Network", format("%s 0x%08X", http_.failed_step(), static_cast<unsigned>(rc)));
    const std::shared_ptr<player::ByteSource> file = player::LocalIo().open("/app0/assets/m0/tracks.mkv");
    if (!file) return fail("Clip", "not in the PKG");
    const uint64_t size = file->size();
    const auto tell = [](const char* when, const server::PieceBuffer::Stats& s) {
        app::logf("pieces: %s: %u fetched, %u broken, %u given up, %u of %u places in use, %u waits, longest %u ms", when, s.fetched, s.spoiled,
                  s.unwanted, s.held, s.places, s.waits, s.longest_wait_ms);
    };
    {
        // The bytes first, as fast as it goes.
        const auto buffer = std::make_shared<server::PieceBuffer>(size, kPiece, kPlaces);
        server::LocalServer local;
        if (!local.start()) return fail("Start", format("%s 0x%08X", local.failed_step(), static_cast<unsigned>(local.error())));
        const std::string film = local.add(buffer);
        server::PretendSwarm swarm(*buffer, *file, kPiece, {0, 20, 5});
        if (!swarm.start()) return fail("Start", "no threads");
        std::vector<uint8_t> whole(size);
        if (file->read(0, whole.data(), static_cast<uint32_t>(size)) != static_cast<int32_t>(size)) return fail("Clip", "cannot be read");
        app::logf("pieces: the whole film");
        const auto all = http_.get(film, 16 * 1024 * 1024);
        tell("whole", buffer->stats());
        if (all.status != 200 || all.body.size() != size || std::memcmp(all.body.data(), whole.data(), size) != 0)
            return fail("The whole film", format("HTTP %d, %lu bytes, %s", all.status, all.body.size(), describe(all).c_str()));
        app::logf("pieces: parts here and there");
        network::RangeConnection connection(http_);
        connection.open(film);
        std::vector<uint8_t> part(700 * 1000);
        for (uint64_t i = 0; i < 12; ++i) {
            const uint64_t first = i * 7919 * 1009 % (size - part.size());
            uint32_t received = 0;
            uint64_t total = 0;
            const auto r = connection.get(first, first + part.size() - 1, part.data(), received, total);
            if (!r.ok || received != part.size() || std::memcmp(part.data(), whole.data() + first, received) != 0)
                return fail("A part", format("at %lu: HTTP %d, %s, %s", first, r.status, r.step, describe(r).c_str()));
        }
        tell("parts", buffer->stats());
    }

    const auto buffer = std::make_shared<server::PieceBuffer>(size, kPiece, kPlaces);
    // The clip needs 0.33 MB a second.
    server::PretendSwarm swarm(*buffer, *file, kPiece, {600 * 1000, 100, 9});
    if (!swarm.start()) return fail("Start", "no threads");
    player::Run run = clip_run();
    Playback playback;
    playback.seeks = {{3000, 12500}, {15500, 5000}, {8000, 17000}};
    playback.stop_ms = 19000;
    playback.then_after = 2;  // while it is watched, not while it jumps
    playback.then_ms = 6000;
    playback.then = [&] {
        app::logf("pieces: the network goes away");
        swarm.cut(0, kCutMs);
    };
    server::DirectIo io(buffer);
    player::Source source;
    source.path = "film";
    source.io = &io;
    source.open_timeout_ms = 30000;
    play(source, run, playback);
    const auto s = buffer->stats();
    tell("film", s);
    app::logf("pieces: %u stalls, sound errors %u, least free memory %lu MB", playback.stats.stalls, run.audio_errors, playback.least_memory >> 20);
    std::string problem = run.error;
    if (problem.empty() && playback.seeks_done < playback.seeks.size()) problem = "not all jumps were made";
    if (problem.empty() && std::llabs(playback.worst_landing_ms) > 50) problem = "a jump landed in the wrong place";
    if (problem.empty() && (run.sync.samples() < 200 || std::fabs(run.sync.worst_ms()) > 100)) problem = "sound and picture are apart";
    if (problem.empty() && run.audio_errors > 0) problem = "sound errors";
    if (problem.empty() && swarm.held_up_ms() < kCutMs / 2) problem = "the cut was not noticed, so it proves nothing";
    if (problem.empty() && run.longest_gap_us > (kCutMs + 5000) * 1000) problem = "it took too long to go on after the cut";
    lines = {run.interrupted    ? "Stopped or used by hand: let it run to the end to finish the test"
             : !problem.empty() ? "Film: " + problem
                                : "It waited and went on. Confirm by eye and ear: beep with flash, also after the pause",
             format("network away %u ms, picture stood %lu ms, %u stalls, slowest jump %u ms, sync worst %+.0f ms", swarm.held_up_ms(),
                    run.longest_gap_us / 1000, playback.stats.stalls, playback.slowest_seek_ms, run.sync.worst_ms()),
             format("%.1f MB of memory for %.1f MB, %u pieces, %u broken and fetched again, %u given up, %lu MB free",
                    static_cast<double>(kPlaces * kPiece) / (1 << 20), static_cast<double>(size) / (1 << 20), s.fetched, s.spoiled, s.unwanted,
                    playback.least_memory >> 20)};
    finish(kPieces, run.interrupted ? Status::Incomplete : problem.empty() ? Status::Pass : Status::Fail);
}

// Shows how it goes until the engine knows the film. False: `problem` says why, or it is ""
// when the user has stopped it.
bool Tests::open_torrent(Card card, torrent::Torrent& engine, std::string& problem) {
    problem.clear();
    const uint64_t from = sceKernelGetProcessTime();
    while (engine.state() == torrent::State::Searching) {
        const auto s = engine.stats();
        cards_[card].lines = {"Looking for those who share it, Circle stops",
                              format("%lu s: %d of %d trackers answered, %d addresses, %d connected", (sceKernelGetProcessTime() - from) / 1000000, s.answered,
                                     s.trackers, s.known, s.connected)};
        draw();
        pad_.poll();
        if (pad_.pressed() & ORBIS_PAD_BUTTON_CIRCLE) return false;
        sceSystemServicePowerTick();
    }
    const auto s = engine.stats();
    app::logf("torrent: %s after %lu ms: %d of %d trackers answered, %d addresses, %d connected",
              engine.state() == torrent::State::Ready ? "ready" : "failed", (sceKernelGetProcessTime() - from) / 1000, s.answered, s.trackers, s.known, s.connected);
    if (engine.state() == torrent::State::Ready) return true;
    problem = engine.error();
    return false;
}

namespace {
std::string describe(const torrent::Stats& s) {
    return format("%d of %d peers give, %.1f MB, %.1f wasted, %u broken pieces, %u of %u places, longest wait %u ms, loop %u ms", s.giving, s.connected,
                  static_cast<double>(s.received) / 1e6, static_cast<double>(s.wasted) / 1e6, s.spoiled, s.pieces.held, s.pieces.places,
                  s.pieces.longest_wait_ms, s.longest_loop_ms);
}
}  // namespace

void Tests::run_torrent() {
    constexpr uint32_t kPiece = 256 * 1024;
    auto& lines = cards_[kTorrent].lines;
    const auto fail = [&](const std::string& part, const std::string& problem) {
        lines = {part + ": " + problem};
        finish(kTorrent, Status::Fail);
    };
    const std::shared_ptr<player::ByteSource> file = player::LocalIo().open("/app0/assets/m0/tracks.mkv");
    if (!file) return fail("Clip", "not in the PKG");
    lines = {"Computing the checksums..."};
    draw();
    const uint64_t hashing = sceKernelGetProcessTime();
    const std::string info = torrent::describe_file(*file, "tracks.mkv", kPiece);
    const double hash_speed = static_cast<double>(file->size()) / static_cast<double>(std::max<uint64_t>(sceKernelGetProcessTime() - hashing, 1));
    app::logf("torrent: reading and SHA-1 %.0f MB/s", hash_speed);

    // The clip needs 0.33 MB a second.
    using Manners = torrent::PretendSeeder::Manners;
    std::vector<std::unique_ptr<torrent::PretendSeeder>> sharing;
    std::vector<uint16_t> ports{1};  // nobody is there
    for (const Manners& m : {Manners{400000, 0, 0}, Manners{400000, 0, 0}, Manners{40000, 0, 0}, Manners{400000, 6, 0}, Manners{400000, 0, 40}}) {
        sharing.push_back(std::make_unique<torrent::PretendSeeder>(file, info, kPiece, m));
        if (!sharing.back()->start()) return fail("Start", "those who share do not start");
        ports.push_back(sharing.back()->port());
    }
    torrent::PretendTracker tracker(ports);
    if (!tracker.start()) return fail("Start", "the tracker does not start");
    torrent::Options options;
    options.memory = 10 * kPiece;
    options.allow_local = true;
    options.give_up_ms = 20000;
    torrent::Torrent engine(options);
    torrent::Source source;
    source.hash = torrent::sha1(info.data(), info.size());
    source.trackers = {tracker.address()};
    std::string problem;
    if (!engine.start(source)) return fail("Engine", engine.error());
    if (!open_torrent(kTorrent, engine, problem)) return fail("Engine", problem.empty() ? "stopped" : problem);

    player::Run run = clip_run();
    Playback playback;
    playback.seeks = {{3000, 12500}, {15500, 5000}, {8000, 17000}};
    playback.stop_ms = 19000;
    playback.slow_line = true;
    torrent::TorrentIo io(engine);
    player::Source film;
    film.path = "film";
    film.io = &io;
    film.open_timeout_ms = 30000;
    play(film, run, playback);
    const auto s = engine.stats();
    app::logf("torrent: %s", describe(s).c_str());
    const uint64_t stopping = sceKernelGetProcessTime();
    engine.stop();
    const uint64_t stop_ms = (sceKernelGetProcessTime() - stopping) / 1000;
    app::logf("torrent: stopped after %lu ms, %u stalls, least free memory %lu MB", stop_ms, playback.stats.stalls, playback.least_memory >> 20);
    problem = seek_problem(run, playback);
    if (problem.empty() && playback.slowest_seek_ms + playback.settle_us / 1000 > 6000) problem = "the jumps took too long";
    lines = {run.interrupted    ? "Stopped or used by hand: let it run to the end to finish the test"
             : !problem.empty() ? "Film: " + problem
                                : "The engine works. Confirm by eye and ear: beep with flash after every jump",
             format("%.1f MB received, %.1f wasted, %u broken pieces found, slowest jump %u + %lu ms, gap %lu ms, sync worst %+.0f ms",
                    static_cast<double>(s.received) / 1e6, static_cast<double>(s.wasted) / 1e6, s.spoiled, playback.slowest_seek_ms,
                    playback.settle_us / 1000, run.longest_gap_us / 1000, run.sync.worst_ms()),
             format("SHA-1 %.0f MB/s, loop at most %u ms, stopped in %lu ms, %lu MB free", hash_speed, s.longest_loop_ms, stop_ms, playback.least_memory >> 20)};
    finish(kTorrent, run.interrupted ? Status::Incomplete : problem.empty() ? Status::Pass : Status::Fail);
}

// Numbers only: how much of this the console can do.
void Tests::run_heavy() {
    auto& lines = cards_[kHeavy].lines;
    lines = {"Preparing 96 MB..."};
    draw();
    const size_t before = platform::free_memory().application;
    size_t least = before;
    uint64_t drawn_at = 0;
    const torrent::HeavyResult r = torrent::check_heavy(64 * 1024 * 1024, [&](const torrent::Stats& s) {
        const uint64_t now = sceKernelGetProcessTime();
        least = std::min(least, platform::free_memory().application);
        if (now - drawn_at > 500 * 1000) {
            drawn_at = now;
            sceSystemServicePowerTick();
            lines = {"Reading at the speed of the film, Circle stops", describe(s)};
            draw();
        }
        pad_.poll();
        return !(pad_.pressed() & ORBIS_PAD_BUTTON_CIRCLE);
    });
    app::logf("torrent: heavy: %s", describe(r.stats).c_str());
    const bool stopped = r.error == "stopped";
    lines = {r.error.empty() ? "The engine keeps up with 12 Mbit/s" : "Engine: " + r.error,
             format("first bytes %u ms, jump %u ms, waited %u ms; %.1f MB, %.1f wasted, loop at most %u ms", r.first_ms, r.jump_ms, r.waited_ms,
                    static_cast<double>(r.stats.received) / 1e6, static_cast<double>(r.stats.wasted) / 1e6, r.stats.longest_loop_ms),
             format("memory: %lu MB free before, at least %lu MB during it", before >> 20, least >> 20)};
    finish(kHeavy, stopped ? Status::Incomplete : r.error.empty() ? Status::Pass : Status::Fail);
}

// Real people on the internet. The film may be shared by everybody.
void Tests::run_sintel() {
    auto& lines = cards_[kSintel].lines;
    http_.init();
    torrent::Options options;
    options.memory = 12 * 1024 * 1024;  // 80 s of this film
    options.fetchers = [this] { return std::make_unique<network::TrackerWeb>(http_); };
    torrent::Torrent engine(options);
    torrent::Source source;
    torrent::parse_hash("08ada5a7a6183aae1e09d831df6748d566095a10", source.hash);
    source.trackers = torrent::kPublicTrackers;
    std::string problem;
    if (!engine.start(source) || !open_torrent(kSintel, engine, problem)) {
        lines = {problem.empty() ? "Stopped" : problem, "The other torrent test needs no internet: it tells whether the engine works"};
        finish(kSintel, problem.empty() ? Status::Incomplete : Status::Fail);
        return;
    }
    app::logf("torrent: %s, %lu bytes", engine.file_name().c_str(), engine.film()->size());
    player::Run run;
    Playback playback;
    playback.seeks = {{30000, 300000}};
    playback.stop_ms = 330000;
    torrent::TorrentIo io(engine);
    player::Source film;
    film.path = "film";
    film.io = &io;
    film.open_timeout_ms = 120000;
    play(film, run, playback);
    const auto s = engine.stats();
    app::logf("torrent: %s", describe(s).c_str());
    engine.stop();
    problem = run.error;
    if (problem.empty() && playback.seeks_done < playback.seeks.size()) problem = "the jump was not made";
    if (problem.empty() && std::llabs(playback.worst_landing_ms) > 100) problem = "the jump landed in the wrong place";
    if (problem.empty() && (run.sync.samples() < 500 || std::fabs(run.sync.worst_ms()) > 100)) problem = "sound and picture are apart";
    if (problem.empty() && run.audio_errors > 0) problem = "sound errors";
    lines = {run.interrupted    ? "Stopped or used by hand: let it run to the end to finish the test"
             : !problem.empty() ? "Film: " + problem
                                : "A real torrent plays. Confirm by eye and ear: smooth, and voices fit the lips",
             format("first picture %u ms, jump %u ms, %u stalls, longest stand %lu ms, sync worst %+.0f ms", playback.first_picture_ms,
                    playback.slowest_seek_ms, playback.stats.stalls, run.longest_gap_us / 1000, run.sync.worst_ms()),
             format("%d of %d trackers, %d addresses, %d connected, %d give, %.1f MB, %.1f wasted, %lu MB free", s.answered, s.trackers, s.known, s.connected,
                    s.giving, static_cast<double>(s.received) / 1e6, static_cast<double>(s.wasted) / 1e6, playback.least_memory >> 20)};
    finish(kSintel, run.interrupted ? Status::Incomplete : problem.empty() ? Status::Pass : Status::Fail);
}

void Tests::run_seek() {
    cards_[kSeek].lines = {"Opening, Circle stops"};
    draw();
    player::Run run = clip_run();
    Playback playback;
    playback.seeks = {{3000, 12500}, {15500, 5000}, {8000, 17000}};
    playback.stop_ms = 19000;
    const std::string network = play_stream(kMediaServer, "clip.mp4", run, playback);
    const std::string problem = seek_problem(run, playback);
    cards_[kSeek].lines = {
        run.interrupted    ? "Stopped or used by hand: let it run to the end to finish the test"
        : !problem.empty() ? problem
                           : "Jumps are exact. Confirm by eye and ear: beep with flash after every jump",
        format("%lu/%lu jumps, slowest %u ms, worst landing %+ld ms, sync worst %+.0f ms, longest gap %lu ms",
               playback.seeks_done, playback.seeks.size(), playback.slowest_seek_ms, playback.worst_landing_ms,
               run.sync.worst_ms(), static_cast<unsigned long>(run.longest_gap_us / 1000)),
        network};
    finish(kSeek, run.interrupted ? Status::Incomplete : problem.empty() ? Status::Pass : Status::Fail);
}

// No network, so only the player itself is tested.
void Tests::run_deep() {
    player::LocalIo io;
    player::Source source;
    source.path = "/app0/assets/m0/tracks.mkv";
    source.io = &io;
    player::Run run = clip_run();
    Playback playback;
    play(source, run, playback);
    report_video(kDeep, run, playback,
                 format("first picture after %u ms, convert %.1f ms on 4 cores, %u dropped, %u stalls",
                        playback.first_picture_ms, playback.convert_ms, playback.stats.dropped_frames,
                        playback.stats.stalls));
}

// The film must follow the sound at every speed.
void Tests::run_pace() {
    player::LocalIo io;
    player::Source source;
    source.path = "/app0/assets/m0/tracks.mkv";
    source.io = &io;
    player::Run run = clip_run();
    Playback playback;
    playback.paces = {{2000, 200, 0}, {11000, 50, 0}, {14000, 100, 0}};
    play(source, run, playback);
    std::string problem = run.error, measured;
    for (const auto& p : playback.paces) {
        measured += format("%s%s: %.2f", measured.empty() ? "" : ", ", app::speed_text(p.percent).c_str(), p.measured / 100);
        if (problem.empty() && std::fabs(p.measured - p.percent) > p.percent * 0.03) problem = "The film does not keep to the speed";
    }
    if (problem.empty() && !run.finished) problem = "It did not reach the end";
    if (problem.empty() && run.audio_errors) problem = format("%u audio errors", run.audio_errors);
    if (problem.empty() && std::fabs(run.sync.worst_ms()) > 100) problem = "Picture and sound are apart";
    if (problem.empty() && run.longest_gap_us > 200 * 1000) problem = "The picture froze";
    cards_[kPace].lines = {run.interrupted ? "Stopped or used by hand: let it run to the end to finish the test"
                           : !problem.empty() ? problem : "The speeds are right. Confirm by ear: the beeps keep their pitch",
                           "measured " + measured,
                           format("sync worst %+.0f ms, longest gap %lu ms, %u pictures left out, %u stalls", run.sync.worst_ms(),
                                  static_cast<unsigned long>(run.longest_gap_us / 1000), playback.stats.dropped_frames, playback.stats.stalls)};
    finish(kPace, run.interrupted ? Status::Incomplete : problem.empty() ? Status::Pass : Status::Fail);
}

// The clip has a numbered subtitle in the first 1.5 of every 2 seconds, see
// make-tracks-clip.sh.
void Tests::run_tracks() {
    player::LocalIo io;
    player::Source source;
    source.path = "/app0/assets/m0/tracks.mkv";
    source.io = &io;
    std::vector<uint8_t> file;
    if (!read_file("/app0/assets/m0/tracks.srt", file)) {
        cards_[kTracks].lines = {"Cannot read the bundled subtitles"};
        finish(kTracks, Status::Fail);
        return;
    }
    next_cues_ = player::parse_subtitles(std::string(file.begin(), file.end()));
    player::Run run = clip_run();
    Playback playback;
    playback.choices = {{4800, 0, 0}, {8800, 1, 0}, {12800, 1, 1}, {16800, 0, -1}};
    playback.subtitle_ok = [](const player::Engine& player, uint64_t ms, const std::string& text) {
        const int track = player.subtitle_track();
        const std::string number = std::to_string(ms / 2000);
        const std::string want = track == 0   ? "English subtitle number " + number
                                 : track == 1 ? "Sous-titre fran\u00e7ais num\u00e9ro " + number +
                                                    "\nDeuxi\u00e8me ligne : \u00e9 \u00e0 \u00e7 \u0153"
                                              : "Subtitle " + number + " from a separate file";
        const uint64_t into = ms % 2000;
        if (into > 1995 || (into > 1470 && into < 1530)) return true;  // rounding
        return text == (into < 1500 ? want : "");
    };
    play(source, run, playback);
    const auto& s = playback.stats;
    std::string problem = run.error;
    if (problem.empty() && !run.finished) problem = "did not reach the end";
    if (problem.empty() && playback.subtitles_wrong > 0) problem = "wrong subtitle " + playback.first_wrong;
    if (problem.empty() && playback.subtitles_right < 400) problem = "subtitles missing";
    if (problem.empty() && (run.sync.samples() < 400 || std::fabs(run.sync.worst_ms()) > 100))
        problem = "sound and picture are apart";
    cards_[kTracks].lines = {
        run.interrupted    ? "Stopped or used by hand: let it run to the end to finish the test"
        : !problem.empty() ? problem
                           : "Subtitles are right. Confirm by ear: high beeps, low from 9 to 17 s, then high",
        format("%u pictures with the right subtitle, %u wrong, %lu sound and %lu subtitle tracks", playback.subtitles_right,
               playback.subtitles_wrong, player_.info().audio.size(), player_.info().subtitles.size()),
        format("sync worst %+.0f ms, longest gap %lu ms, %u stalls", run.sync.worst_ms(),
               static_cast<unsigned long>(run.longest_gap_us / 1000), s.stalls)};
    finish(kTracks, run.interrupted ? Status::Incomplete : problem.empty() ? Status::Pass : Status::Fail);
}

void Tests::run_keyboard() {
    std::string text = "caf\u00e9", error;
    const auto result = input::edit_text("Stremio PS4: type something", false, text, error, [this] { draw(); });
    pad_.poll();  // the button that closed the keyboard is not for us
    auto& lines = cards_[kKeyboard].lines;
    if (result == input::KeyboardResult::Done) lines = {"Received: '" + text + "'", "Is this what you typed?"};
    else lines = {result == input::KeyboardResult::Failed ? error : "Closed without confirming"};
    finish(kKeyboard, result == input::KeyboardResult::Done     ? Status::Pass
                      : result == input::KeyboardResult::Failed ? Status::Fail
                                                                : Status::Incomplete);
}

// How much video the connection can carry, and whether several help.
void Tests::run_speed() {
    cards_[kSpeed].lines = {"Measuring..."};
    draw();
    const std::string url = std::string(kMediaServer) + "hevc.mkv";
    std::vector<std::string> lines;
    bool pass = true;
    for (const int connections : {1, 4, 8}) {
        const network::Speed s = network::measure_speed(http_, url, connections);
        pass = pass && s.failures == 0;
        lines.push_back(format("%d connection%s: %.1f MB in %u ms, %.1f Mbit/s, %u failed", connections,
                               connections > 1 ? "s" : "", static_cast<double>(s.bytes) / (1 << 20), s.milliseconds,
                               s.milliseconds ? static_cast<double>(s.bytes) * 8 / 1000 / s.milliseconds : 0.0,
                               s.failures));
    }
    cards_[kSpeed].lines = lines;
    finish(kSpeed, pass ? Status::Pass : Status::Fail);
}

// Splits the time to reach a server into its parts. Run it first after starting
// the app: only then does it show the cold start.
void Tests::run_timing() {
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

void Tests::run_selected() {
    const Card card = static_cast<Card>(selected_);
    cards_[card].status = Status::Running;
    draw();
    switch (card) {
        case kDeep: run_deep(); break;
        case kPace: run_pace(); break;
        case kTracks: run_tracks(); break;
        case kKeyboard: run_keyboard(); break;
        case kFull: run_stream(card, "hevc.mkv"); break;
        case kHls: run_stream(card, "hls/clip.m3u8"); break;
        case kMkv: run_stream(card, "clip.mkv"); break;
        case kSeek: run_seek(); break;
        case kSpeed: run_speed(); break;
        case kTiming: run_timing(); break;
        case kServer: run_server(); break;
        case kPieces: run_pieces(); break;
        case kTorrent: run_torrent(); break;
        case kHeavy: run_heavy(); break;
        case kSintel: run_sintel(); break;
        case kHttps: run_http(card, kCinemetaUrl); break;
        case kApi: run_http(card, kApiUrl); break;
        case kTls: run_tls(); break;
        case kJson: run_json(); break;
        case kController: run_controller(); break;
        case kCrash:
            app::logf("crash: on purpose");
            *reinterpret_cast<volatile int*>(0x10) = 1;
            break;
    }
}

void Tests::run(const std::string& crash_report) {
    if (!crash_report.empty()) {
        auto& lines = cards_[kCrash].lines;
        lines = {"The last run crashed and was recorded", crash_report.substr(0, crash_report.find('\n'))};
        cards_[kCrash].status = Status::Pass;
    }
    draw();
    for (;;) {
        pad_.poll();
        const uint32_t pressed = pad_.pressed();
        const int count = static_cast<int>(cards_.size());
        if (pressed & (ORBIS_PAD_BUTTON_OPTIONS | ORBIS_PAD_BUTTON_CIRCLE)) return;
        if (pressed & ORBIS_PAD_BUTTON_UP) selected_ = (selected_ + count - 1) % count;
        if (pressed & ORBIS_PAD_BUTTON_DOWN) selected_ = (selected_ + 1) % count;
        if (pressed & ORBIS_PAD_BUTTON_CROSS) run_selected();
        draw();
    }
}

}  // namespace

namespace app {
void run_tests(ui::Display& display, const ui::Font& font, input::Pad& pad, network::HttpClient& http,
               const std::string& crash_report) {
    // Too large for the stack.
    std::make_unique<Tests>(display, font, pad, http)->run(crash_report);
}
}  // namespace app
