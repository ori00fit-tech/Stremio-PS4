#include "app/player_screen_ps4.h"

#include <orbis/Pad.h>
#include <orbis/SystemService.h>
#include <orbis/libkernel.h>

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "app/log.h"
#include "network/network_io_ps4.h"
#include "network/patience.h"
#include "network/tracker_web_ps4.h"
#include "platform/files.h"
#include "platform/memory_ps4.h"
#include "player/local_io_ps4.h"
#include "server/direct_io.h"
#include "torrent/link.h"
#include "ui/theme.h"
#include "ui/words.h"

namespace app {
namespace {
using State = player::VideoPlayer::State;
constexpr uint64_t kSecond = 1000 * 1000;
constexpr uint64_t kBarTime = 4 * kSecond;
constexpr uint64_t kSeekDelay = 400 * 1000;  // also before fetching subtitles
constexpr uint64_t kLogEvery = 300ull * 1000 * 1000;  // a line about a long film
constexpr size_t kMaxDropped = 4;
constexpr uint64_t kKeptFree = 100 * 1024 * 1024;  // of the memory, by a torrent
constexpr uint64_t kPatience = 30 * kSecond;  // without a first picture, before another source is offered
constexpr uint64_t kSlow = 700 * 1000;  // without a new picture: waiting for the network

bool is_arabic_script(const std::string& language) {
    const std::string name = language_name(language);
    return name == "Arabic" || name == "Persian" || name == "Urdu";
}

std::vector<SubtitleChoice> film_subtitles(const std::vector<player::Track>& tracks) {
    std::vector<SubtitleChoice> all;
    for (size_t n = 0; n < tracks.size(); ++n)
        if (tracks[n].supported)
            all.push_back({SubtitleChoice::Kind::Track, static_cast<int>(n), "", language_name(tracks[n].language),
                           tracks[n].title.empty() ? "In the film" : "In the film: " + tracks[n].title});
    return all;
}
}  // namespace

bool PlayerScreen::play(const stremio::Stream& stream, const std::string& title, uint64_t start_ms,
                        Listener& listener, bool others) {
    stop_ = offered_ = another_ = false;
    others_ = others;
    local_ = stream.local;
    download_at_us_ = 0;
    target_ms_ = -1;
    note_.clear();
    subtitles_ = {};
    subtitles_decided_ = menu_drawn_ = facts_drawn_ = tone_mapped_ = false;
    draw_ms_ = 0;
    subtitle_delay_ms_ = 0;
    addon_subtitles_.reset();
    menu_ = {};
    sounds_ = {};
    player_.set_subtitles({});
    player_.set_subtitle_delay(0);
    app::logf("play: '%s' from %s, %lu subtitle files, from %lu ms on", title.c_str(),
              stream.local ? "a file" : stream.torrent ? "others who share it" : network::server_of(stream.url).c_str(), static_cast<unsigned long>(stream.subtitles.size()), start_ms);
    const bool finished = loop(stream, title, start_ms, listener);
    drop_download();
    return finished;
}

std::unique_ptr<torrent::Torrent> PlayerScreen::start_torrent(const std::string& link) {
    left_.erase(std::remove_if(left_.begin(), left_.end(), [](const auto& t) { return t->over(); }), left_.end());
    torrent::Source source;
    if (!torrent::parse_link(link, source)) return nullptr;
    // The rest is for the player and for pictures.
    const uint64_t free = platform::free_memory().application, most = free > kKeptFree ? free - kKeptFree : 0;
    torrent::Options options;
    options.memory = std::min<uint64_t>(options.memory, most);
    options.most_memory = std::min<uint64_t>(128 * 1024 * 1024, most);
    options.fetchers = [this] { return std::make_unique<network::TrackerWeb>(http_); };
    auto torrent = std::make_unique<torrent::Torrent>(options);
    app::logf("torrent: %lu trackers, up to %lu MB of %lu MB", static_cast<unsigned long>(source.trackers.size()), options.memory >> 20, free >> 20);
    torrent->start(source);  // when it fails, its state says so
    return torrent;
}

bool PlayerScreen::loop(const stremio::Stream& stream, const std::string& title, uint64_t start_ms,
                        Listener& listener) {
    outcome_ = {};
    auto canvas = display_.canvas();
    draw_player_page(canvas, font_, title, "Opening...", "", false);
    display_.present();

    std::unique_ptr<torrent::Torrent> torrent;
    if (stream.torrent && !(torrent = start_torrent(stream.url))) {
        show_failure(title, "The address of this torrent is not understood", "");
        return false;
    }
    std::unique_ptr<server::DirectIo> file_io;
    if (stream.local) {
        // Only this one file: what it says about others does not count.
        std::shared_ptr<player::ByteSource> file = player::LocalIo().open(stream.url);
        if (!file) {
            app::logf("play: the file cannot be opened");
            show_failure(title, "This file cannot be read. Is the disk still there?", "");
            return false;
        }
        file_io = std::make_unique<server::DirectIo>(std::move(file));
    }
    std::unique_ptr<torrent::TorrentIo> torrent_io;
    if (torrent) torrent_io = std::make_unique<torrent::TorrentIo>(*torrent);
    network::NetworkIo io(http_, stream.server ? network::server_of(stream.url) : "");
    watched_.erase(std::remove_if(watched_.begin(), watched_.end(), [](const auto& w) { return w->done.load(); }), watched_.end());
    struct Watching {
        PlayerScreen& self;
        ~Watching() {
            self.watch_->stop();
            self.watched_.push_back(std::move(self.watch_));
        }
    } watching{*this};
    watch_ = std::make_unique<ServerWatch>(http_);
    const ServerWatch& watch = *watch_;
    if (stream.server) watch_->start(stream.url);
    else watch_->done = true;
    const auto news = [&] {
        if (!torrent) return watch.text();
        const auto file = torrent->film();
        const uint64_t ms = player_.duration_ms();
        return torrent::status_text(torrent->stats(), file && ms ? static_cast<double>(file->size()) * 1000 / static_cast<double>(ms) : 0);
    };
    uint64_t news_at = 0;
    double fastest = 0;  // bytes a second
    std::string opening_text, latest;
    player::Source source;
    source.path = torrent || file_io ? "film" : stream.url;
    source.io = file_io ? static_cast<player::MediaIo*>(file_io.get()) : torrent ? static_cast<player::MediaIo*>(torrent_io.get()) : &io;
    source.open_timeout_ms = stream.server || torrent ? 300000 : 120000;  // the network code gives up earlier
    source.start_ms = start_ms;
    source.choose_sound = [wanted = settings_.sound](const std::vector<player::Track>& tracks, int usual) {
        const auto fits = [&](int n) {
            const auto& t = tracks[static_cast<size_t>(n)];
            return t.supported && language_name(t.language) == wanted;
        };
        if (wanted.empty() || (usual >= 0 && fits(usual))) return usual;
        for (int n = 0; n < static_cast<int>(tracks.size()); ++n)
            if (fits(n)) return n;
        return usual;
    };
    source.choose_subtitles = [wanted = settings_.subtitles](const std::vector<player::Track>& tracks) {
        const auto all = film_subtitles(tracks);
        const SubtitleChoice* const found = choice_for(all, wanted);
        return found ? found->track : -1;
    };
    const uint64_t opened_at = platform::now_us();
    first_picture_ms_ = 0;
    player_.set_sound_delay(settings_.sound_delay);
    player_.open(source);

    player::Rect rect{};
    // Time spent on the colours of HDR, and how long those pictures were to be seen.
    constexpr int kHdrWindow = 48;
    uint64_t hdr_us = 0, hdr_from_ms = 0;
    uint32_t hdr_dropped = 0;
    int hdr_pictures = 0, hdr_speed = player::kNormalSpeed;
    bool hdr_told = false, hdr_too_slow = false;
    bool started = false, bar_shown = false, jumped = false;
    double rates = 0;  // megabits a second, one each second
    int rates_seen = 0;
    uint64_t facts_at = 0, logged_at = 0;
    uint64_t told_at = 0, awake_at = 0, picture_at = 0, bar_drawn_at = 0;
    while (!stop_ && (player_.state() == State::Opening || player_.state() == State::Playing)) {
        const uint64_t now = platform::now_us();
        if (now - awake_at > kSecond) {  // or the console would dim the screen
            awake_at = now;
            sceSystemServicePowerTick();
        }
        pad_.poll();
        if (menu_open()) press_menu(pad_.pressed());
        else press(pad_.pressed());
        if (started) collect_subtitles(stream, listener);
        manage_download();
        if (now > news_at + kSecond / 2) {
            news_at = now, latest = news();
            if (torrent) fastest = std::max(fastest, torrent->stats().bytes_a_second);
        }
        const bool offer = others_ && !started && now - opened_at > kPatience;
        if (const std::string text = started ? "" : io.server_busy() ? "The server is busy, trying again..." : latest; !started && (text != opening_text || offer != offered_)) {
            opening_text = text;
            offered_ = offer;
            draw_player_page(canvas, font_, title, "Opening...", text, false, offer);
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
                first_picture_ms_ = (now - opened_at) / 1000;
                logged_at = now - kLogEvery + 15 * kSecond;  // soon for the first time
                bar_until_us_ = now + kBarTime;
                const auto& i = player_.info();
                app::logf("play: first picture after %lu ms, %s, %ux%u%s, %lu sound, %lu subtitle tracks",
                          (now - opened_at) / 1000, i.format.c_str(), i.width, i.height, i.hdr ? " HDR" : "",
                          static_cast<unsigned long>(i.audio.size()), static_cast<unsigned long>(i.subtitles.size()));
                canvas.rect(0, 0, canvas.width(), canvas.height(), 0);
                listener.started();
            }
            // At another speed the colours have more time, or less.
            if (player_.speed() != hdr_speed) hdr_speed = player_.speed(), hdr_too_slow = false, hdr_pictures = 0;
            if (jumped) hdr_pictures = 0;
            if (jumped || now - told_at > kSecond) {
                listener.at(player_.position_ms(), player_.duration_ms(), jumped);
                told_at = now;
                jumped = false;
                ++outcome_.watched_s;
                if (const auto s = player_.stats(); s.ahead_video_ms > 500) {
                    rates += static_cast<double>(s.ahead_bytes) * 8 / 1000 / static_cast<double>(s.ahead_video_ms);
                    ++rates_seen;
                }
            }
            picture_at = now;
            const player::Rect to = player::fit(static_cast<int>(image.width * player_.info().pixel_shape + 0.5), image.height, canvas.width(), canvas.height());
            // The bar and subtitles may have covered the black parts.
            canvas.rect(0, 0, canvas.width(), to.y, 0);
            canvas.rect(0, to.y + to.h, canvas.width(), canvas.height() - to.y - to.h, 0);
            canvas.rect(0, to.y, to.x, to.h, 0);
            canvas.rect(to.x + to.w, to.y, canvas.width() - to.x - to.w, to.h, 0);
            rect = to;
            if (hdr_too_slow) image.hdr = nullptr;
            const uint64_t draw_from = platform::now_us();
            converter_.draw(image, canvas.row(0), canvas.stride(), rect);
            const uint64_t draw_us = platform::now_us() - draw_from;
            draw_ms_ += (static_cast<double>(draw_us) / 1000 - draw_ms_) * (draw_ms_ > 0 ? 0.05 : 1);
            tone_mapped_ = image.hdr != nullptr;
            if (image.hdr) {
                const uint64_t at = player_.position_ms();
                const uint32_t dropped = player_.stats().dropped_frames;
                if (hdr_pictures == 0) hdr_us = 0, hdr_from_ms = at, hdr_dropped = dropped;
                hdr_us += draw_us;
                if (++hdr_pictures > kHdrWindow) {
                    // Pale colours are better than a film that stutters.
                    const uint64_t shown_us = (at - hdr_from_ms) * 1000 * 100 / static_cast<uint64_t>(hdr_speed);
                    hdr_too_slow = hdr_us > shown_us * 6 / 10 || (dropped > hdr_dropped + 4 && hdr_us > shown_us * 3 / 10);
                    if (hdr_too_slow || !hdr_told)
                        app::logf("play: HDR colours take %.1f ms, a picture lasts %.1f ms%s", static_cast<double>(hdr_us) / 1000 / hdr_pictures,
                                  static_cast<double>(at - hdr_from_ms) / kHdrWindow, hdr_too_slow ? ": too slow, left out" : "");
                    hdr_told = true;
                    hdr_pictures = 0;
                }
            }
        }
        const bool waiting = started && !player_.paused() && now > picture_at + kSlow;
        const bool bar = started && !menu_open() && (player_.paused() || waiting || target_ms_ >= 0 || now < bar_until_us_);
        if (fresh) {
            // In black bars below the picture if there are any, but above ours.
            const int bottom = std::min(canvas.height() - 48, bar ? canvas.height() - kPlayerBar - 8 : canvas.height());
            if (const auto drawn = player_.subtitle_picture()) draw_subtitle_picture(canvas, *drawn, bar ? bottom : canvas.height());
            if (const std::string above = player_.subtitle(true); !above.empty())
                draw_subtitle(canvas, font_, above, ui::kMargin, 48, canvas.width() - 2 * ui::kMargin, canvas.height() / 2,
                              settings_.subtitle_size, true);
            const std::string text = player_.subtitle();
            if (!text.empty()) draw_subtitle(canvas, font_, text, ui::kMargin, 0, canvas.width() - 2 * ui::kMargin, bottom,
                                              settings_.subtitle_size);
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
            b.subtitles = subtitles_name();
            b.speed = player_.speed();
            b.note = !waiting ? note_ : io.server_busy() ? "The server is busy, trying again..." : !latest.empty() ? latest : local_ ? "Waiting for the disk..." : "Waiting for the network...";
            draw_player_bar(canvas, font_, b);
            bar_drawn_at = now;
        }
        bar_shown = bar;
        const bool new_facts = started && facts_open_ && (!facts_drawn_ || now > facts_at + kSecond / 2);
        if (new_facts) {
            facts_at = now;
            facts_pixels_.resize(size_t{kFactsWidth} * kFactsHeight);
            ui::Canvas panel(facts_pixels_.data(), kFactsWidth, kFactsHeight, kFactsWidth);
            draw_player_facts(panel, font_, facts(io, torrent.get()));
        }
        const bool facts_changes = started && (facts_open_ ? fresh || new_facts : facts_drawn_);
        if (facts_changes) draw_facts(canvas, fresh);
        if (started && now > logged_at + kLogEvery) {
            logged_at = now;
            std::string line;
            for (const auto& [name, value] : facts_lines(facts(io, torrent.get()))) line += "; " + name + ": " + value;
            app::logf("play: at %lu s%s", player_.position_ms() / 1000, line.c_str());
        }
        const bool menu_changes = started && (menu_open() ? fresh || menu_dirty_ || !menu_drawn_ : menu_drawn_);
        if (menu_changes) draw_menu(canvas, fresh);
        if (fresh || draw_bar || menu_changes || facts_changes) display_.present();
        else sceKernelUsleep(1000);
    }

    const bool failed = player_.state() == State::Failed;
    const std::string error = player_.error();
    const uint64_t position = player_.position_ms();
    const bool finished = player_.state() == State::Finished;
    if (started) {
        listener.at(finished ? player_.duration_ms() : position, player_.duration_ms(), jumped);
        listener.ended(failed && !stop_);
    }
    player_.close();
    const auto s = player_.stats();
    outcome_.started = started;
    outcome_.gave_up = !started && (failed || another_);
    outcome_.mbit_a_second = rates_seen ? rates / rates_seen : 0;
    outcome_.shown = s.video_frames, outcome_.dropped = s.dropped_frames, outcome_.stalls = s.stalls;
    const auto net = io.stats();
    app::logf("play: ended at %lu ms%s, %u pictures, %u dropped, %u stalls, sound errors %u, %u requests (%u failed), %.1f MB",
              position, stop_ ? " by the user" : failed ? " with an error" : "", s.video_frames, s.dropped_frames, s.stalls,
              s.audio_errors, net.requests, net.failures, static_cast<double>(net.bytes) / (1 << 20));
    if (torrent) {
        const auto t = torrent->stats();
        const std::string why = torrent->error();
        if (t.received > 8000000) {
            settings_.line_kb = line_after(settings_.line_kb, fastest);
            app::logf("torrent: at most %.1f MB a second, %.1f remembered", fastest / 1e6, settings_.line_kb / 1e3);
            if (!kept_.save()) app::logf("settings: cannot be written");
        }
        app::logf("torrent: %d of %d trackers answered, %d addresses, %d connected, %d give, %.1f MB, %.1f wasted, %u broken pieces, %u places of %u KB, longest wait %u ms, loop %u ms",
                  t.answered, t.trackers, t.known, t.connected, t.giving, static_cast<double>(t.received) / 1e6, static_cast<double>(t.wasted) / 1e6,
                  t.spoiled, t.pieces.places, t.piece_length >> 10, t.pieces.longest_wait_ms, t.longest_loop_ms);
        const uint64_t leaving = platform::now_us();
        torrent->leave();
        app::logf("torrent: left after %lu ms, %lu MB are free", (platform::now_us() - leaving) / 1000, platform::free_memory().application >> 20);
        left_.push_back(std::move(torrent));
        if (!failed || stop_) return started && finished;
        const std::string reason = !why.empty() ? why
                                 : s.video_frames == 0 && t.received < 1000000 ? "Those who share it do not give it to you now. Try a stream that more people share" : error;
        app::logf("play: %s. %s", error.c_str(), reason.c_str());
        show_failure(title, reason, reason == error ? "" : "(" + error + ")");
        return false;
    }
    if (!failed || stop_) return started && finished;
    if (local_) {
        app::logf("play: %s", error.c_str());
        show_failure(title, position ? "The file cannot be read any further. Is the disk still there?" : error, position ? "(" + error + ")" : "");
        return false;
    }
    const auto& e = io.last_error();
    char detail[256] = "";
    if (*e.step || e.status)
        std::snprintf(detail, sizeof detail, "Last request: HTTP %d, %s, %s 0x%08X", e.status, network::cause_text(e.cause()),
                      e.step, static_cast<unsigned>(e.error));
    app::logf("play: %s. %s", error.c_str(), detail);
    std::string reason = network::plain_reason(e.status, e.cause());
    if (e.status == 200 && std::string(e.step) == network::kPageStep) reason = "The address leads to a page or a notice, not to a film. Try another stream";
    else if (e.status == 200 && !position) reason = "The server only sends the whole film at once, which cannot be played";
    if (stream.server && e.status / 100 != 4) {
        if (!watch.text().empty()) app::logf("play: %s", watch.text().c_str());
        if (e.cause() == network::Cause::Connection) reason = "Your streaming server cannot be reached. Is Stremio open on the computer?";
        else if (!position && player_.stats().video_frames == 0 && (e.error < 0 || e.status >= 500)) reason = "Your streaming server did not get the film. Try a stream that more people share";
    }
    if (!reason.empty()) app::logf("play: %s", reason.c_str());
    show_failure(title, reason.empty() ? error : reason, reason.empty() ? detail : "(" + error + ") " + detail);
    return false;
}

void PlayerScreen::show_failure(const std::string& title, const std::string& error, const std::string& detail) {
    auto canvas = display_.canvas();
    draw_player_page(canvas, font_, title, "This stream cannot be played", error + (detail.empty() ? "" : "\n" + detail), true, others_);
    display_.present();
    do {
        sceKernelUsleep(10000);
        pad_.poll();
        another_ = others_ && (pad_.pressed() & ORBIS_PAD_BUTTON_TRIANGLE);
    } while (!another_ && !(pad_.pressed() & (ORBIS_PAD_BUTTON_CIRCLE | ORBIS_PAD_BUTTON_CROSS)));
}

void PlayerScreen::press(uint32_t pressed) {
    if (!pressed) return;
    if (pressed & ORBIS_PAD_BUTTON_CIRCLE) stop_ = true;
    if (player_.state() == State::Opening && offered_ && (pressed & ORBIS_PAD_BUTTON_TRIANGLE)) stop_ = another_ = true;
    if (player_.state() != State::Playing) return;
    bar_until_us_ = platform::now_us() + kBarTime;
    if (pressed & ORBIS_PAD_BUTTON_CROSS) player_.set_paused(!player_.paused());
    if (pressed & ORBIS_PAD_BUTTON_LEFT) jump(-10000);
    if (pressed & ORBIS_PAD_BUTTON_RIGHT) jump(10000);
    if (pressed & ORBIS_PAD_BUTTON_L1) jump(-60000);
    if (pressed & ORBIS_PAD_BUTTON_R1) jump(60000);
    if (pressed & (ORBIS_PAD_BUTTON_L2 | ORBIS_PAD_BUTTON_R2)) {
        player_.set_speed(player::next_speed(player_.speed(), pressed & ORBIS_PAD_BUTTON_L2 ? -1 : 1));
        app::logf("play: speed %d %%", player_.speed());
    }
    if (pressed & ORBIS_PAD_BUTTON_SQUARE) open_sounds();
    if (pressed & ORBIS_PAD_BUTTON_TRIANGLE && !sounds_.is_open()) menu_.open(subtitles_);
    if (pressed & ORBIS_PAD_BUTTON_OPTIONS) facts_open_ = !facts_open_;
}

// Several presses add up to one jump: each one costs a request.
void PlayerScreen::jump(int64_t ms) {
    const auto length = static_cast<int64_t>(player_.duration_ms());
    if (length == 0) return;
    const int64_t from = target_ms_ >= 0 ? target_ms_ : static_cast<int64_t>(player_.position_ms());
    target_ms_ = std::clamp<int64_t>(from + ms, 0, std::max<int64_t>(0, length - 5000));
    target_set_us_ = platform::now_us();
}

void PlayerScreen::open_sounds() {
    std::vector<SoundMenu::Track> tracks;
    for (const auto& t : player_.info().audio) {
        std::string name = ui::tr(language_name(t.language)) + (t.title.empty() ? "" : ui::comma() + t.title) + ui::comma() + t.codec;
        if (t.channels > 0) name += ui::comma() + ui::tr(t.channels > 5 ? "surround" : t.channels == 1 ? "mono" : "stereo");
        tracks.push_back({std::move(name), t.supported});
    }
    sounds_.open(std::move(tracks), player_.audio_track());
}

void PlayerScreen::press_menu(uint32_t pressed) {
    constexpr struct { uint32_t bit; Button button; } kButtons[] = {
        {ORBIS_PAD_BUTTON_UP, Button::Up},         {ORBIS_PAD_BUTTON_DOWN, Button::Down},
        {ORBIS_PAD_BUTTON_LEFT, Button::Left},     {ORBIS_PAD_BUTTON_RIGHT, Button::Right},
        {ORBIS_PAD_BUTTON_L1, Button::L1},         {ORBIS_PAD_BUTTON_R1, Button::R1},
        {ORBIS_PAD_BUTTON_CROSS, Button::Cross},   {ORBIS_PAD_BUTTON_CIRCLE, Button::Circle},
        {ORBIS_PAD_BUTTON_SQUARE, Button::Square}, {ORBIS_PAD_BUTTON_TRIANGLE, Button::Triangle}};
    for (const auto& b : kButtons) {
        if (!(pressed & b.bit)) continue;
        menu_dirty_ = true;
        if (sounds_.is_open()) {
            const auto wish = sounds_.press(b.button, settings_.sound_delay);
            if (wish == SoundMenu::Result::Chosen) player_.select_tracks(sounds_.chosen(), player_.subtitle_track());
            if (wish == SoundMenu::Result::Delay) player_.set_sound_delay(settings_.sound_delay);
            if (!sounds_.is_open() && !kept_.save()) app::logf("settings: cannot be written");
            continue;
        }
        const auto result = menu_.press(b.button, settings_, subtitle_delay_ms_);
        if (result == SubtitleMenu::Result::Delay) player_.set_subtitle_delay(subtitle_delay_ms_);
        if (result == SubtitleMenu::Result::Chosen) {
            subtitles_decided_ = true;
            settings_.subtitles = menu_.chosen().language;
            show_subtitles(menu_.chosen());
        }
        if (result == SubtitleMenu::Result::Chosen || result == SubtitleMenu::Result::Size)
            if (!kept_.save()) app::logf("settings: cannot be written");
    }
}

// Tracks of the film, files of the stream, files of the add-ons.
void PlayerScreen::collect_subtitles(const stremio::Stream& stream, Listener& listener) {
    auto fresh = listener.subtitles();
    if (fresh == addon_subtitles_) return;
    addon_subtitles_ = std::move(fresh);
    std::vector<SubtitleChoice> all = film_subtitles(player_.info().subtitles);
    const auto add = [&](const stremio::Subtitles& s) {
        const SubtitleChoice c{SubtitleChoice::Kind::File, -1, s.url, language_name(s.language),
                               (s.addon.empty() ? "With the stream" : s.addon) + (s.label.empty() ? "" : ": " + s.label)};
        if (std::none_of(all.begin(), all.end(), [&](const auto& o) { return o.same(c); })) all.push_back(c);
    };
    for (const auto& s : stream.subtitles) add(s);
    const bool ours = addon_subtitles_->url == stream.url;  // not still those of the last film
    if (ours)
        for (const auto& s : addon_subtitles_->files) add(s);
    app::logf("play: %lu subtitles to choose from%s", static_cast<unsigned long>(all.size()),
              ours && addon_subtitles_->loading ? ", more to come" : "");
    menu_.set_choices(std::move(all), ours && addon_subtitles_->loading);
    menu_dirty_ = true;
    if (subtitles_decided_) return;
    if (const SubtitleChoice* found = choice_for(menu_.choices(), settings_.subtitles)) {
        subtitles_decided_ = true;
        show_subtitles(*found);
        menu_.set_chosen(subtitles_);
    }
}

void PlayerScreen::show_subtitles(const SubtitleChoice& choice) {
    app::logf("play: subtitles '%s', %s", choice.language.c_str(), choice.label.c_str());
    subtitles_ = choice;
    note_.clear();
    drop_download();
    download_at_us_ = 0;
    player_.set_subtitles({});
    if (player_.subtitle_track() != choice.track) player_.select_tracks(player_.audio_track(), choice.track);
    if (choice.kind != SubtitleChoice::Kind::File) return;
    note_ = "Loading subtitles...";
    download_at_us_ = platform::now_us() + kSeekDelay;
}

void PlayerScreen::draw_menu(ui::Canvas& canvas, bool fresh) {
    constexpr int kX = SubtitleMenu::kX, kY = SubtitleMenu::kY, kW = SubtitleMenu::kWidth, kH = SubtitleMenu::kHeight;
    constexpr size_t kRow = size_t{kW} * sizeof(uint32_t);
    under_menu_.resize(size_t{kW} * kH);
    const auto under = [this](int y) { return under_menu_.data() + static_cast<size_t>(y) * kW; };
    if (!menu_open()) {
        for (int y = 0; y < kH && !fresh; ++y) std::memcpy(canvas.row(kY + y) + kX, under(y), kRow);
        menu_drawn_ = false;
        return;
    }
    for (int y = 0; y < kH && (fresh || !menu_drawn_); ++y) std::memcpy(under(y), canvas.row(kY + y) + kX, kRow);
    if (sounds_.is_open()) sounds_.draw(canvas, font_, settings_.sound_delay);
    else menu_.draw(canvas, font_, settings_, subtitle_delay_ms_);
    menu_drawn_ = true;
    menu_dirty_ = false;
}

void PlayerScreen::draw_facts(ui::Canvas& canvas, bool fresh) {
    constexpr size_t kRow = size_t{kFactsWidth} * sizeof(uint32_t);
    under_facts_.resize(size_t{kFactsWidth} * kFactsHeight);
    for (int y = 0; y < kFactsHeight; ++y) {
        uint32_t* const row = canvas.row(kFactsY + y) + kFactsX;
        uint32_t* const under = under_facts_.data() + static_cast<size_t>(y) * kFactsWidth;
        if (fresh || (facts_open_ && !facts_drawn_)) std::memcpy(under, row, kRow);
        std::memcpy(row, facts_open_ ? facts_pixels_.data() + static_cast<size_t>(y) * kFactsWidth : under, kRow);
    }
    facts_drawn_ = facts_open_;
}

PlayerFacts PlayerScreen::facts(const network::NetworkIo& io, const torrent::Torrent* torrent) const {
    const auto& i = player_.info();
    const auto s = player_.stats();
    const auto net = io.stats();
    const auto memory = platform::free_memory();
    PlayerFacts f;
    f.first_picture_ms = first_picture_ms_;
    if (torrent) {
        const auto t = torrent->stats();
        char line[128];
        std::snprintf(line, sizeof line, "%d of %d give, %.1f MB a second, %.0f MB, %u of %u pieces", t.giving, t.connected, t.bytes_a_second / 1e6,
                      static_cast<double>(t.received) / 1e6, t.pieces.held, t.pieces.places);
        f.torrent = line;
    }
    f.container = i.format;
    f.video = std::string(i.codec == player::VideoCodec::H264 ? "H.264" : "HEVC") + ", profile " + std::to_string(i.profile) +
              ", level " + std::to_string(i.level) + (i.hdr ? i.hlg ? ", HLG" : ", HDR10 (PQ)" : "");
    f.width = i.width, f.height = i.height;
    if (i.picture_us > 0) f.pictures_a_second = 1e6 / static_cast<double>(i.picture_us);
    if (s.ahead_video_ms > 500) f.kbit_a_second = s.ahead_bytes * 8 / s.ahead_video_ms;
    f.sound = i.has_audio ? i.audio_codec + ", " + std::to_string(i.channels) + " channels, " + std::to_string(i.sample_rate) + " Hz" : "none";
    const int track = player_.subtitle_track();
    f.subtitles = subtitles_.kind == SubtitleChoice::Kind::Off ? "off"
                : subtitles_.kind == SubtitleChoice::Kind::File || track < 0 ? "a file, " + subtitles_.language
                : i.subtitles[static_cast<size_t>(track)].codec + " in the film, " + subtitles_.language;
    f.ahead_video_ms = s.ahead_video_ms, f.ahead_sound_ms = s.ahead_sound_ms, f.ahead_bytes = s.ahead_bytes;
    f.shown = s.video_frames, f.dropped = s.dropped_frames, f.stalls = s.stalls, f.recoveries = s.recoveries;
    f.draw_ms = draw_ms_, f.copy_ms = display_.copy_ms(), f.decode_ms = s.decode_ms;
    f.sound_delay_ms = settings_.sound_delay;
    f.speed = player_.speed();
    if (i.hdr) f.colors = tone_mapped_ ? "HDR colours" : "HDR colours left out";
    int64_t late = 0;
    f.paused = player_.paused();
    f.has_sync = player_.sync_offset(late);
    f.sync_ms = static_cast<int>(late / 1000);
    f.requests = net.requests, f.failures = net.failures, f.bytes = net.bytes;
    f.free_application = memory.application, f.free_video = memory.video;
    return f;
}

void PlayerScreen::Download::run(const std::string& url, const std::string& language, bool local) {
    network::Reply reply;
    network::Patience patience;
    if (local && platform::read_file(url, reply.body)) reply.status = 200;
    else if (local) reply.error = "the file cannot be read";
    while (!cancelled && !local) {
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

void PlayerScreen::ServerWatch::start(const std::string& film) {
    const bool ok = thread.start("server", 256 * 1024, [this, address = stremio::stats_address(film)] {
        while (!stopped) {
            stremio::ServerStats stats;
            const auto reply = web.get(address, 4 * 1024 * 1024);
            if (reply.status == 200 && stremio::parse(reply.body, stats)) {
                const platform::Lock lock(mutex);
                said = stremio::stats_text(stats);
            }
            for (int i = 0; i < 40 && !stopped; ++i) platform::sleep_us(50 * 1000);
        }
        done = true;
    });
    if (!ok) done = true;
}

void PlayerScreen::ServerWatch::stop() {
    stopped = true;
    web.cancel();
}

std::string PlayerScreen::ServerWatch::text() const {
    const platform::Lock lock(mutex);
    return said;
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
void PlayerScreen::manage_download() {
    dropped_.erase(std::remove_if(dropped_.begin(), dropped_.end(), [](const auto& d) { return d->done.load(); }),
                   dropped_.end());
    const uint64_t now = platform::now_us();
    if (download_at_us_ != 0 && now >= download_at_us_ && dropped_.size() < kMaxDropped) {
        download_at_us_ = 0;
        const SubtitleChoice file = subtitles_;
        download_ = std::make_unique<Download>(http_);
        const bool ok = download_->thread.start("subtitles", 256 * 1024,
                                                [d = download_.get(), file, local = local_] { d->run(file.url, file.language, local); });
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
    std::string name = ui::tr(language_name(t.language));
    if (!t.title.empty()) name += ui::comma() + t.title;
    if (tracks.size() > 1) name += " (" + std::to_string(n + 1) + "/" + std::to_string(tracks.size()) + ")";
    return name;
}

std::string PlayerScreen::subtitles_name() const {
    if (subtitles_.kind != SubtitleChoice::Kind::Off) return subtitles_.language;
    return menu_.choices().empty() ? "none" : "off";
}

}  // namespace app
