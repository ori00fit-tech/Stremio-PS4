#include "app/player_screen_ps4.h"

#include <orbis/Pad.h>
#include <orbis/SystemService.h>
#include <orbis/libkernel.h>

#include <algorithm>
#include <cstdio>

#include "app/log.h"
#include "network/network_io_ps4.h"
#include "network/patience.h"
#include "ui/theme.h"

namespace app {
namespace {
using State = player::VideoPlayer::State;
constexpr uint64_t kSecond = 1000 * 1000;
constexpr uint64_t kBarTime = 4 * kSecond;
constexpr uint64_t kSeekDelay = 400 * 1000;  // also before fetching subtitles
constexpr size_t kMaxDropped = 4;
constexpr uint64_t kSlow = 700 * 1000;  // without a new picture: waiting for the network

bool is_arabic_script(const std::string& language) {
    const std::string name = language_name(language);
    return name == "Arabic" || name == "Persian" || name == "Urdu";
}
}  // namespace

void PlayerScreen::play(const stremio::Stream& stream, const std::string& title, uint64_t start_ms,
                        Listener& listener) {
    stop_ = false;
    download_at_us_ = 0;
    file_subtitles_ = target_ms_ = -1;
    note_.clear();
    player_.set_subtitles({});
    app::logf("play: '%s' from %s, %lu subtitle files, from %lu ms on", title.c_str(),
              network::server_of(stream.url).c_str(), static_cast<unsigned long>(stream.subtitles.size()), start_ms);
    loop(stream, title, start_ms, listener);
    drop_download();
}

void PlayerScreen::loop(const stremio::Stream& stream, const std::string& title, uint64_t start_ms,
                        Listener& listener) {
    auto canvas = display_.canvas();
    draw_player_page(canvas, font_, title, "Opening...", "", false);
    display_.present();

    network::NetworkIo io(http_);
    player::Source source;
    source.path = stream.url;
    source.io = &io;
    source.open_timeout_ms = 120000;  // the network code gives up earlier
    source.start_ms = start_ms;
    const uint64_t opened_at = platform::now_us();
    player_.open(source);

    player::Rect rect{};
    bool started = false, bar_shown = false, opening_busy = false, jumped = false;
    uint64_t told_at = 0, awake_at = 0, picture_at = 0, bar_drawn_at = 0;
    while (!stop_ && (player_.state() == State::Opening || player_.state() == State::Playing)) {
        const uint64_t now = platform::now_us();
        if (now - awake_at > kSecond) {  // or the console would dim the screen
            awake_at = now;
            sceSystemServicePowerTick();
        }
        pad_.poll();
        press(pad_.pressed(), stream);
        manage_download(stream);
        if (!started && io.server_busy() != opening_busy) {
            opening_busy = !opening_busy;
            draw_player_page(canvas, font_, title, "Opening...", opening_busy ? "The server is busy, trying again..." : "", false);
            display_.present();
        }
        if (target_ms_ >= 0 && now > target_set_us_ + kSeekDelay) {
            player_.seek(static_cast<uint64_t>(target_ms_));
            jumped = true;
            target_ms_ = -1;
        }

        player::Nv12Image image;
        const bool fresh = player_.update(image);
        if (fresh) {
            if (!started) {
                started = true;
                bar_until_us_ = now + kBarTime;
                const auto& i = player_.info();
                app::logf("play: first picture after %lu ms, %s, %ux%u%s, %lu sound, %lu subtitle tracks",
                          (now - opened_at) / 1000, i.format.c_str(), i.width, i.height, i.hdr ? " HDR" : "",
                          static_cast<unsigned long>(i.audio.size()), static_cast<unsigned long>(i.subtitles.size()));
                canvas.rect(0, 0, canvas.width(), canvas.height(), 0);
                listener.started();
            }
            if (jumped || now - told_at > kSecond) {
                listener.at(player_.position_ms(), player_.duration_ms(), jumped);
                told_at = now;
                jumped = false;
            }
            picture_at = now;
            const player::Rect to = player::fit(image.width, image.height, canvas.width(), canvas.height());
            // The bar and subtitles may have covered the black parts.
            canvas.rect(0, 0, canvas.width(), to.y, 0);
            canvas.rect(0, to.y + to.h, canvas.width(), canvas.height() - to.y - to.h, 0);
            canvas.rect(0, to.y, to.x, to.h, 0);
            canvas.rect(to.x + to.w, to.y, canvas.width() - to.x - to.w, to.h, 0);
            rect = to;
            converter_.draw(image, canvas.row(0), canvas.stride(), rect);
        }
        const bool waiting = started && !player_.paused() && now > picture_at + kSlow;
        const bool bar = started && (player_.paused() || waiting || target_ms_ >= 0 || now < bar_until_us_);
        if (fresh) {
            // In black bars below the picture if there are any, but above ours.
            const int bottom = std::min(canvas.height() - 48, bar ? canvas.height() - kPlayerBar - 8 : canvas.height());
            const std::string text = player_.subtitle();
            if (!text.empty()) draw_subtitle(canvas, font_, text, ui::kMargin, 0, canvas.width() - 2 * ui::kMargin, bottom);
        }
        // Without new pictures the bar still follows the buttons.
        const bool draw_bar = bar && (fresh || !bar_shown || now - bar_drawn_at > 100 * 1000);
        if (draw_bar) {
            PlayerBar b;
            b.title = title;
            b.seeking = target_ms_ >= 0;
            b.position_ms = b.seeking ? static_cast<uint64_t>(target_ms_) : player_.position_ms();
            b.duration_ms = player_.duration_ms();
            b.paused = player_.paused();
            b.sound = sound_name();
            b.subtitles = subtitles_name(stream);
            b.note = !waiting ? note_ : io.server_busy() ? "The server is busy, trying again..." : "Waiting for the network...";
            draw_player_bar(canvas, font_, b);
            bar_drawn_at = now;
        }
        bar_shown = bar;
        if (fresh || draw_bar) display_.present();
        else sceKernelUsleep(1000);
    }

    const bool failed = player_.state() == State::Failed;
    const std::string error = player_.error();
    const uint64_t position = player_.position_ms();
    if (started) {
        const bool finished = player_.state() == State::Finished;
        listener.at(finished ? player_.duration_ms() : position, player_.duration_ms(), jumped);
        listener.ended(failed && !stop_);
    }
    player_.close();
    const auto s = player_.stats();
    const auto net = io.stats();
    app::logf("play: ended at %lu ms%s, %u pictures, %u dropped, %u stalls, sound errors %u, %u requests (%u failed), %.1f MB",
              position, stop_ ? " by the user" : failed ? " with an error" : "", s.video_frames, s.dropped_frames, s.stalls,
              s.audio_errors, net.requests, net.failures, static_cast<double>(net.bytes) / (1 << 20));
    if (!failed || stop_) return;
    const auto& e = io.last_error();
    char detail[256] = "";
    if (*e.step || e.status)
        std::snprintf(detail, sizeof detail, "Last request: HTTP %d, %s, %s 0x%08X", e.status, network::cause_text(e.cause()),
                      e.step, static_cast<unsigned>(e.error));
    app::logf("play: %s. %s", error.c_str(), detail);
    show_failure(title, error, detail);
}

void PlayerScreen::show_failure(const std::string& title, const std::string& error, const std::string& detail) {
    auto canvas = display_.canvas();
    draw_player_page(canvas, font_, title, "This stream cannot be played", error + (detail.empty() ? "" : "\n" + detail), true);
    display_.present();
    do {
        sceKernelUsleep(10000);
        pad_.poll();
    } while (!(pad_.pressed() & (ORBIS_PAD_BUTTON_CIRCLE | ORBIS_PAD_BUTTON_CROSS)));
}

void PlayerScreen::press(uint32_t pressed, const stremio::Stream& stream) {
    if (!pressed) return;
    if (pressed & ORBIS_PAD_BUTTON_CIRCLE) stop_ = true;
    if (player_.state() != State::Playing) return;
    bar_until_us_ = platform::now_us() + kBarTime;
    if (pressed & ORBIS_PAD_BUTTON_CROSS) player_.set_paused(!player_.paused());
    if (pressed & ORBIS_PAD_BUTTON_LEFT) jump(-10000);
    if (pressed & ORBIS_PAD_BUTTON_RIGHT) jump(10000);
    if (pressed & ORBIS_PAD_BUTTON_L1) jump(-60000);
    if (pressed & ORBIS_PAD_BUTTON_R1) jump(60000);
    if (pressed & ORBIS_PAD_BUTTON_SQUARE) next_sound();
    if (pressed & ORBIS_PAD_BUTTON_TRIANGLE) next_subtitles(stream);
}

// Several presses add up to one jump: each one costs a request.
void PlayerScreen::jump(int64_t ms) {
    const auto length = static_cast<int64_t>(player_.duration_ms());
    if (length == 0) return;
    const int64_t from = target_ms_ >= 0 ? target_ms_ : static_cast<int64_t>(player_.position_ms());
    target_ms_ = std::clamp<int64_t>(from + ms, 0, std::max<int64_t>(0, length - 5000));
    target_set_us_ = platform::now_us();
}

void PlayerScreen::next_sound() {
    const auto& tracks = player_.info().audio;
    const int count = static_cast<int>(tracks.size());
    for (int step = 1; step < count; ++step) {
        const int n = (std::max(0, player_.audio_track()) + step) % count;
        if (!tracks[static_cast<size_t>(n)].supported) continue;
        player_.select_tracks(n, player_.subtitle_track());
        return;
    }
}

// None, then the tracks of the film, then the files of the add-on.
void PlayerScreen::next_subtitles(const stremio::Stream& stream) {
    note_.clear();
    drop_download();
    download_at_us_ = 0;
    const auto& tracks = player_.info().subtitles;
    if (file_subtitles_ < 0) {
        for (int n = player_.subtitle_track() + 1; n < static_cast<int>(tracks.size()); ++n)
            if (tracks[static_cast<size_t>(n)].supported) return player_.select_tracks(player_.audio_track(), n);
    }
    if (player_.subtitle_track() >= 0) player_.select_tracks(player_.audio_track(), -1);
    player_.set_subtitles({});
    if (++file_subtitles_ >= static_cast<int>(stream.subtitles.size())) file_subtitles_ = -1;
    else {
        note_ = "Loading subtitles...";
        download_at_us_ = platform::now_us() + kSeekDelay;
    }
}

void PlayerScreen::Download::run(const std::string& url, const std::string& language) {
    network::Reply reply;
    network::Patience patience;
    while (!cancelled) {
        reply = web.get(url, 8 * 1024 * 1024);
        const auto now_ms = [] { return platform::now_us() / 1000; };
        const uint32_t pause_ms = patience.failed(now_ms());
        // It competes with the film for a busy server.
        const uint32_t wait = network::is_busy(reply.status) ? 10 * 1000 : pause_ms;
        if (reply.status == 200 || (reply.status != 0 && !network::may_pass(reply.status, 0, network::Cause::None)) ||
            patience.failing_ms(now_ms()) + wait > network::opening_limit_ms(false, reply.status))
            break;
        for (uint32_t slept = 0; slept < wait && !cancelled; slept += 50) platform::sleep_us(50 * 1000);
    }
    if (!cancelled) {
        if (reply.status == 200) cues = player::parse_subtitles(reply.body, is_arabic_script(language));
        error = reply.status == 0 ? reply.error : reply.status != 200 ? "HTTP " + std::to_string(reply.status) : "";
        if (error.empty() && cues.empty()) error = "no text in it";
    }
    done = true;
}

void PlayerScreen::Download::cancel() {
    cancelled = true;
    web.cancel();
}

void PlayerScreen::drop_download() {
    if (!download_) return;
    download_->cancel();
    dropped_.push_back(std::move(download_));
}

// Fetches the chosen file, a moment after the last press, and passes its text on.
void PlayerScreen::manage_download(const stremio::Stream& stream) {
    dropped_.erase(std::remove_if(dropped_.begin(), dropped_.end(), [](const auto& d) { return d->done.load(); }),
                   dropped_.end());
    const uint64_t now = platform::now_us();
    if (download_at_us_ != 0 && now >= download_at_us_ && dropped_.size() < kMaxDropped) {
        download_at_us_ = 0;
        const auto& file = stream.subtitles[static_cast<size_t>(file_subtitles_)];
        download_ = std::make_unique<Download>(http_);
        const bool ok = download_->thread.start("subtitles", 256 * 1024,
                                                [d = download_.get(), file] { d->run(file.url, file.language); });
        if (!ok) {
            download_.reset();
            note_ = "No thread for the subtitles";
        }
    }
    if (!download_ || !download_->done) return;
    app::logf("play: subtitle file: %lu entries, error '%s'", static_cast<unsigned long>(download_->cues.size()),
              download_->error.c_str());
    note_ = download_->error.empty() ? "" : "Subtitles: " + download_->error;
    if (!note_.empty()) bar_until_us_ = now + kBarTime;
    player_.set_subtitles(std::move(download_->cues));
    download_.reset();
}

std::string PlayerScreen::sound_name() const {
    const int n = player_.audio_track();
    const auto& tracks = player_.info().audio;
    if (n < 0 || n >= static_cast<int>(tracks.size())) return "none";
    const auto& t = tracks[static_cast<size_t>(n)];
    std::string name = language_name(t.language);
    if (!t.title.empty()) name += ", " + t.title;
    if (tracks.size() > 1) name += " (" + std::to_string(n + 1) + "/" + std::to_string(tracks.size()) + ")";
    return name;
}

std::string PlayerScreen::subtitles_name(const stremio::Stream& stream) const {
    const int n = player_.subtitle_track();
    const auto& tracks = player_.info().subtitles;
    if (n >= 0 && n < static_cast<int>(tracks.size())) return language_name(tracks[static_cast<size_t>(n)].language);
    if (file_subtitles_ >= 0) return language_name(stream.subtitles[static_cast<size_t>(file_subtitles_)].language);
    return tracks.empty() && stream.subtitles.empty() ? "none" : "off";
}

}  // namespace app
