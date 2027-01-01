// The settings, as games have them: pages at the top, lines with their values, and beside
// them what the chosen line means, what there is to choose and how it will look.
#include <algorithm>
#include <cmath>
#include <utility>

#include "app/player_view.h"
#include "app/shell.h"
#include "app/sound_menu.h"
#include "app/translation.h"
#include "ui/theme.h"
#include "ui/words.h"

namespace app {
using namespace ui;
namespace {

enum Setting {
    kSubtitles, kSubtitleSize, kSubtitleColor, kSubtitleBox, kTranslate,
    kSound, kSoundDelay, kNextEpisode,
    kQuality, kStreamOrder, kChangeSource, kTorrents, kServer,
    kLanguage, kMotion, kReset, kVersion
};
struct Page {
    const char* name;
    std::vector<int> lines;
};
const std::vector<Page>& pages() {
    static const std::vector<Page> all{{"Subtitles", {kSubtitles, kSubtitleSize, kSubtitleColor, kSubtitleBox, kTranslate}},
                                       {"Sound and playing", {kSound, kSoundDelay, kNextEpisode}},
                                       {"Sources", {kQuality, kStreamOrder, kChangeSource, kTorrents, kServer}},
                                       {"System", {kLanguage, kMotion, kReset, kVersion}}};
    return all;
}

constexpr int kTabsY = 128, kTabHigh = 56, kTop = 224;
constexpr int kHigh = 88, kLineGap = 8, kListWide = 1040;
constexpr int kPanelX = kMargin + kListWide + 40, kPanelPad = 32;
constexpr int kChoice = 52;
constexpr double kComesUp = 40;  // pixels, a new page
constexpr const char* kLanguages[] = {"", "ar", "en"};
constexpr int kSizeStep = 15, kDelayStep = 20;  // percent, ms

// The languages of the player, after what stands for none.
std::vector<std::string> languages(const char* none) {
    auto all = language_names();
    all.insert(all.begin(), none);
    return all;
}
int place_of(const std::string& language) {
    const auto all = language_names();
    const auto at = std::find(all.begin(), all.end(), language);
    return at == all.end() ? 0 : static_cast<int>(at - all.begin()) + 1;
}
std::string language_at(int n) { return n <= 0 ? "" : language_names()[static_cast<size_t>(n - 1)]; }

// Points to the left, or to the right.
void arrow(Canvas& c, int x, int y, bool right, Color color) {
    constexpr int kWide = 11;
    for (int i = 0; i < kWide; ++i) {
        const int half = right ? kWide - i : i + 1;
        c.rect(x + i, y - half, 1, 2 * half, color);
    }
}
}  // namespace

struct Shell::SettingLine {
    enum class Kind { Choice, Switch, Slider, Door, Fact } kind = Kind::Choice;
    const char* name = "";
    std::string about;
    std::vector<std::string> choices = {};  // Choice
    int at = 0;                             // of the choices; Switch: 0 or 1; Slider: the value
    int least = 0, most = 0;                // Slider
    std::string value = {};                 // Slider, Door and Fact
    std::string state = {};                 // how it is now, in a sentence
    Color color = kMuted;                   // of that
    bool as_written = false;                // the choices are not translated
    bool idle = false;                      // does nothing at present
};

int Shell::setting() const { return pages()[static_cast<size_t>(setting_page_)].lines[static_cast<size_t>(setting_at_)]; }

Shell::SettingLine Shell::setting_line(int which) const {
    using Kind = SettingLine::Kind;
    const Settings& s = settings_.now;
    SettingLine l;
    const auto choice = [&](const char* name, const char* about, std::vector<std::string> all, int at) {
        l.name = name, l.about = about, l.choices = std::move(all), l.at = at;
    };
    const auto one_of_two = [&](const char* name, const char* about, bool on) { l.kind = Kind::Switch, l.name = name, l.about = about, l.at = on; };
    const auto slider = [&](const char* name, const char* about, int now, int least, int most, std::string value) {
        l.kind = Kind::Slider, l.name = name, l.about = about, l.at = now, l.least = least, l.most = most, l.value = std::move(value);
    };
    switch (which) {
        case kSubtitles: choice("Language of the subtitles", "Shown by themselves when there are any in this language", languages("Off"), place_of(s.subtitles)); break;
        case kSubtitleSize:
            slider("Size of the subtitles", "Also with Square in the menu of the player", s.subtitle_size, kSmallestSubtitles, kLargestSubtitles, std::to_string(s.subtitle_size) + "%");
            break;
        case kSubtitleColor: choice("Colour of the subtitles", "Yellow is easier to read over bright pictures", {"White", "Yellow"}, s.subtitle_yellow); break;
        case kSubtitleBox: choice("Behind the subtitles", "A black box helps when the picture is restless", {"Only a dark edge", "A black box"}, s.subtitle_box); break;
        case kTranslate: {
            const bool has_key = !settings_.translation_key().empty(), has_email = Translation::is_email(settings_.translation_key());
            one_of_two("Machine translation",
                       has_email ? "Only without Arabic subtitles. MyMemory sees the English lines, your email and your internet address"
                       : has_key ? "Only without Arabic subtitles. Google sees the English lines and your internet address"
                                 : "Only without Arabic subtitles. MyMemory sees the English lines and your internet address",
                       s.translate);
            l.idle = s.subtitles != "Arabic";
            l.state = !s.translate ? "" : l.idle ? "Works only when the language of the subtitles is Arabic" : has_email ? "On, with your email" : has_key ? "On, with your key" : "On, short episodes only";
            l.color = l.idle ? kBusy : kGood;
            break;
        }
        case kSound: choice("Language of the sound", "Used when the film has it; Square changes it while playing", languages("As in the film"), place_of(s.sound)); break;
        case kSoundDelay:
            slider("Delay of the sound", "When lips and voices do not fit on your television: more if the sound comes too early, less if it comes too late", s.sound_delay, -SoundMenu::kMostDelay,
                   SoundMenu::kMostDelay, (s.sound_delay > 0 ? "+" : "") + std::to_string(s.sound_delay) + " ms");
            break;
        case kNextEpisode: choice("Next episode", "Ten seconds after the end, when it has the same stream", {"Plays by itself", "Waits for Cross"}, !s.next_episode); break;
        case kQuality: {
            const auto at = std::find(std::begin(stremio::kWishes), std::end(stremio::kWishes), s.quality) - std::begin(stremio::kWishes);
            choice("Preferred quality", "Another one is taken when a title does not have it, or when it is too heavy for your line. This console shows at most 1080p",
                   {"The best that works", "1080p", "720p", "480p"}, static_cast<int>(at));
            break;
        }
        case kStreamOrder:
            choice("Order of the streams", "By what the add-ons say about them", {"Best picture first", "Smallest file first", "As the add-ons list them"}, static_cast<int>(s.streams));
            break;
        case kChangeSource: choice("Changing the source", "When the recommended one is too slow or stops, at the same place", {"By itself", "Asks first"}, !s.change_source); break;
        case kTorrents:
            one_of_two("Torrents on this console", "Without a computer. Those who share a film see your internet address", s.torrents);
            if ((l.idle = !s.server.empty())) l.state = "Not used while there is a streaming server", l.color = kBusy;
            break;
        case kServer: {
            using State = stremio::Server::State;
            const auto server = library_.server();
            l.kind = Kind::Door, l.name = "Streaming server", l.about = "Stremio on your computer, in the same network: it plays torrents";
            const bool ready = server->state == State::Ready, failed = server->state == State::Failed;
            l.value = s.server.empty() ? "None" : s.server;
            l.state = s.server.empty() ? "" : failed ? (server->error.empty() ? "not ready" : server->error) : ready ? "ready" : server->state == State::Checking ? "asking..." : "";
            l.color = failed ? kBad : ready ? kGood : kBusy;
            break;
        }
        case kLanguage:
            choice(arabic() ? "اللغة / Language" : "Language / اللغة", "Language of the screens", {}, s.language == "ar" ? 1 : s.language == "en" ? 2 : 0);
            // Whoever does not understand the present one finds his own.
            l.choices = {tr(s.language.empty() ? arabic() ? "As the console: Arabic" : "As the console: English" : "As the console"), "العربية", "English"};
            l.as_written = true;
            break;
        case kMotion: one_of_two("Motion of the screens", "Gliding and fading. Without it everything is there at once", s.motion); break;
        case kReset:
            l.kind = Kind::Door, l.name = "Everything as at first", l.about = "Puts all settings back. The streaming server, the key for the translation, your account, add-ons and history stay";
            break;
        default:
            l.kind = Kind::Fact, l.name = "Version", l.value = "Stremio PS4 " + version_, l.about = "Your data stays in /data/stremio-ps4 when the application is deleted";
            if (!data_note_.empty()) l.about.clear(), l.state = data_note_, l.color = kBad;
            break;
    }
    return l;
}

void Shell::set_setting(int which, int to) {
    Settings& s = settings_.now;
    switch (which) {
        case kSubtitles: s.subtitles = language_at(to); break;
        case kSubtitleSize: s.subtitle_size = to; break;
        case kSubtitleColor: s.subtitle_yellow = to != 0; break;
        case kSubtitleBox: s.subtitle_box = to != 0; break;
        case kTranslate: s.translate = to != 0; break;
        case kSound: s.sound = language_at(to); break;
        case kSoundDelay: s.sound_delay = to; break;
        case kNextEpisode: s.next_episode = to == 0; break;
        case kQuality: s.quality = stremio::kWishes[to]; break;
        case kStreamOrder: s.streams = static_cast<stremio::StreamOrder>(to); break;
        case kChangeSource: s.change_source = to == 0; break;
        case kTorrents: library_.set_torrents(s.torrents = to != 0); break;
        case kLanguage: set_language(s.language = kLanguages[to]); break;
        case kMotion: s.motion = to != 0; break;
        case kReset: {
            Settings fresh;
            fresh.server = s.server, fresh.line_kb = s.line_kb;
            if (s.torrents) library_.set_torrents(false);
            s = fresh;
            set_language(s.language);
            break;
        }
        default: return;
    }
    // A slider goes through many values while the button is held: only the last is written.
    setting_slides_ = which == kSubtitleSize || which == kSoundDelay;
    if (!setting_slides_) write_settings();
}

void Shell::write_settings() {
    save_at_us_ = 0;
    if (!settings_.save()) show_message("This cannot be written: it is only for now.");
}

void Shell::open_settings() {
    screen_ = Screen::Settings;
    setting_page_ = setting_at_ = 0;
    choosing_ = -1;
}

void Shell::press_settings(Button button) {
    using Kind = SettingLine::Kind;
    const int which = setting();
    const SettingLine l = setting_line(which);
    const int count = static_cast<int>(l.choices.size());
    if (choosing_ >= 0) {  // in the list beside
        if (button == Button::Up) choosing_ = std::max(0, choosing_ - 1);
        if (button == Button::Down) choosing_ = std::min(count - 1, choosing_ + 1);
        if (button == Button::L1) choosing_ = std::max(0, choosing_ - 8);
        if (button == Button::R1) choosing_ = std::min(count - 1, choosing_ + 8);
        if (button == Button::Circle) choosing_ = -1;
        if (button == Button::Cross) set_setting(which, std::exchange(choosing_, -1));
        return;
    }
    const int lines = static_cast<int>(pages()[static_cast<size_t>(setting_page_)].lines.size());
    const int step = button == Button::Left ? -1 : button == Button::Right ? 1 : 0;
    switch (button) {
        case Button::Circle: screen_ = Screen::Home; return;
        case Button::Up: setting_at_ = std::max(0, setting_at_ - 1); return;
        case Button::Down: setting_at_ = std::min(lines - 1, setting_at_ + 1); return;
        case Button::L1:
        case Button::R1: {
            const int to = std::clamp(setting_page_ + (button == Button::L1 ? -1 : 1), 0, static_cast<int>(pages().size()) - 1);
            if (to == setting_page_) return;
            setting_page_ = to;
            setting_at_ = 0;
            if (settings_.now.motion) enter_ = kComesUp;
            return;
        }
        case Button::Square:
            if (which == kServer && !settings_.now.server.empty()) set_server("");
            if (which == kTranslate && !settings_.translation_key().empty()) set_translation_key("");
            return;
        case Button::Triangle:
            if (which == kTranslate) action_.kind = Action::Kind::AskKey;
            return;
        case Button::Cross:
            if (which == kServer) action_.kind = Action::Kind::AskServer;
            else if (which == kReset && sure("reset", "Cross again puts all settings back.")) set_setting(kReset, 0), show_message("All settings are as at first.");
            else if (l.kind == Kind::Switch) set_setting(which, !l.at);
            else if (l.kind == Kind::Choice) choosing_ = l.at;
            return;
        default: break;
    }
    if (step == 0) return;
    if (l.kind == Kind::Switch) set_setting(which, !l.at);
    if (l.kind == Kind::Choice) set_setting(which, (l.at + step + count) % count);
    if (l.kind == Kind::Slider) set_setting(which, std::clamp(l.at + step * (which == kSubtitleSize ? kSizeStep : kDelayStep), l.least, l.most));
}

void Shell::draw_settings(Canvas& c) {
    using Kind = SettingLine::Kind;
    draw_heading(c, "Settings", data_note_.empty() ? "For every film, until you choose something else" : data_note_);
    const int right = c.width() - kMargin;

    // The pages.
    const auto chip = [&](int x, const char* text, bool on) {
        c.rect(x, kTabsY + 10, 52, 36, on ? ui::kLine : kCard);
        c.text(font_, x + (52 - Canvas::measure(font_, 22, text)) / 2, kTabsY + 36, 22, on ? kText : kFaint, text);
    };
    const int all = static_cast<int>(pages().size());
    // The buttons are where they are on the controller.
    chip(kMargin, arabic() ? "R1" : "L1", setting_page_ > 0);
    int x = kMargin + 84;
    for (int i = 0; i < all; ++i) {
        const std::string name = tr(pages()[static_cast<size_t>(i)].name);
        const int wide = Canvas::measure(font_, 30, name);
        const bool here = i == setting_page_;
        c.text(font_, x, kTabsY + 38, 30, here ? kText : kMuted, name);
        if (here) c.rect(x, kTabsY + kTabHigh, wide, 5, kAccent);
        x += wide + 56;
    }
    chip(x - 24, arabic() ? "L1" : "R1", setting_page_ + 1 < all);
    c.rect(kMargin, kTabsY + kTabHigh + 5, right - kMargin, 1, ui::kLine);

    // The lines.
    const auto& lines = pages()[static_cast<size_t>(setting_page_)].lines;
    const int up = static_cast<int>(std::lround(enter_));
    const auto draw_one = [&](int i) {
        const bool here = i == setting_at_, live = here && choosing_ < 0;
        const SettingLine l = setting_line(lines[static_cast<size_t>(i)]);
        const int y = kTop + i * (kHigh + kLineGap) + up, middle = y + kHigh / 2, end = kMargin + kListWide - 28;
        c.round(kMargin, y, kListWide, kHigh, kRound, here ? kCardFocus : kCard);
        if (live) place_focus(kMargin, y, kListWide, kHigh), focus_frame(c, kRound, 4);
        const Color bright = l.idle ? kFaint : here ? kText : kMuted;
        const int name_end = c.text(font_, kMargin + 28, middle + 10, 30, kText, tr(l.name), kMargin + 500);
        if (l.kind == Kind::Switch) {
            const bool on = l.at != 0;
            c.round(end - 84, middle - 20, 84, 40, 20, on ? l.idle ? ui::kLine : kAccent : kBackground);
            c.round(end - 84, middle - 20, 84, 40, 20, on && !l.idle ? kAccent : ui::kLine, 256, 2);
            c.round(on ? end - 34 : end - 78, middle - 14, 28, 28, 14, on ? kText : kFaint);
            const std::string text = tr(on ? "On" : "Off");
            c.text(font_, end - 104 - Canvas::measure(font_, 26, text), middle + 9, 26, bright, text);
        } else if (l.kind == Kind::Slider) {
            constexpr int kWide = 280;
            const int from = end - 130 - kWide, span = l.most - l.least;
            // From the middle, when that means nothing.
            const auto place = [&](int value) { return from + kWide * (value - l.least) / span; };
            const int knob = place(l.at), zero = l.least < 0 ? place(0) : from;
            c.round(from, middle - 3, kWide, 6, 3, kBackground);
            c.rect(std::min(knob, zero), middle - 3, std::abs(knob - zero), 6, kAccent);
            if (l.least < 0) c.rect(zero - 1, middle - 10, 2, 20, kFaint);
            c.round(knob - 6, middle - 15, 12, 30, 6, here ? kText : kMuted);
            if (live) arrow(c, from - 34, middle, false, l.at > l.least ? kText : kFaint), arrow(c, from + kWide + 23, middle, true, l.at < l.most ? kText : kFaint);
            c.text(font_, end - Canvas::measure(font_, 26, isolated(l.value)), middle + 9, 26, bright, isolated(l.value));
        } else {
            const bool choice = l.kind == Kind::Choice;
            const std::string text = choice ? l.as_written ? l.choices[static_cast<size_t>(l.at)] : tr(l.choices[static_cast<size_t>(l.at)]) : tr(l.value);
            const int room = end - (name_end + 60), wide = std::min(room, Canvas::measure(font_, 28, text)), left = end - (choice ? 34 : 0) - wide;
            const int count = static_cast<int>(l.choices.size());
            const bool few = choice && count <= 6;
            c.text(font_, left, middle + (few ? 4 : 10), 28, l.kind == Kind::Door && !l.state.empty() ? l.color : bright, text, left + wide + 1);
            if (live && choice) arrow(c, left - 34, middle, false, kText), arrow(c, end - 11, middle, true, kText);
            for (int n = 0; few && n < count; ++n) c.rect(end - 34 - (count - n) * 26 + 4, middle + 22, 22, 4, n == l.at ? kAccent : ui::kLine);
            if (l.kind == Kind::Door && text.empty()) arrow(c, end - 11, middle, true, bright);
        }
    };
    for (int i = 0; i < static_cast<int>(lines.size()); ++i)
        if (i != setting_at_) draw_one(i);
    draw_one(setting_at_);  // its frame may still be on the way over the others

    // What it is about.
    const int which = setting();
    const SettingLine l = setting_line(which);
    const int bottom = c.height() - 96, inner = kPanelX + kPanelPad, inner_end = right - kPanelPad;
    c.round(kPanelX, kTop, right - kPanelX, bottom - kTop, kRound, kCard);
    int y = kTop + 60;
    c.text(font_, inner, y, 34, kText, tr(l.name), inner_end);
    y += 48;
    const auto say = [&](const std::string& text, Color color) {
        for (const auto& line : Canvas::wrap(font_, 26, tr(text), inner_end - inner, 5)) c.text(font_, inner, y, 26, color, line), y += 40;
    };
    if (!l.about.empty()) say(l.about, kMuted);
    if (!l.state.empty()) y += 10, say(l.state, l.color);
    y += 8;
    const bool sample = which == kSubtitleSize || which == kSubtitleColor || which == kSubtitleBox;
    if (l.kind == Kind::Choice) {
        const int count = static_cast<int>(l.choices.size()), at = choosing_ >= 0 ? choosing_ : l.at;
        const int room = std::clamp((bottom - (sample ? 300 : 24) - y) / kChoice, 1, count), first = std::clamp(at - room / 2, 0, std::max(0, count - room));
        for (int n = first; n < first + room; ++n, y += kChoice) {
            const bool here = n == choosing_, now = n == l.at;
            if (here) c.round(inner - 16, y, inner_end - inner + 32, kChoice - 4, kRound, kCardFocus), place_focus(inner - 16, y, inner_end - inner + 32, kChoice - 4), focus_frame(c, kRound, 3);
            c.round(inner, y + 14, 20, 20, 10, now ? kAccent : kFaint, 256, 2);
            if (now) c.round(inner + 5, y + 19, 10, 10, 5, kAccent);
            const auto& name = l.choices[static_cast<size_t>(n)];
            c.text(font_, inner + 40, y + 33, 26, here || now ? kText : kMuted, l.as_written ? name : tr(name), inner_end - 20);
        }
        if (first > 0) c.text(font_, inner_end - 20, y - room * kChoice + 30, 26, kMuted, "...");
        if (first + room < count) c.text(font_, inner_end - 20, y - 24, 26, kMuted, "...");
    }
    if (sample) {
        // As large as over a film, whose place a sky at dusk takes.
        constexpr int kPicture = 240;
        const int top = bottom - kPicture - 24, wide = inner_end - inner;
        c.rect(inner, top, wide, kPicture, 0x7FA6C9);
        c.shade(inner, top, wide, kPicture, 0x2A2140, 0, 235);
        c.rect(inner, top + kPicture - 46, wide, 46, 0x151022);
        Settings look = settings_.now;
        if (choosing_ >= 0) (which == kSubtitleColor ? look.subtitle_yellow : look.subtitle_box) = choosing_ != 0;
        const bool in_arabic = settings_.now.subtitles == "Arabic" || (settings_.now.subtitles.empty() && arabic());
        c.clip(inner, top, wide, kPicture);
        draw_subtitle(c, font_, in_arabic ? "هكذا تظهر الترجمة" : "Subtitles look like this", inner, top, wide, kPicture - 8, look.subtitle_size, false, subtitle_color(look), look.subtitle_box);
        c.no_clip();
    }

    const bool has_key = !settings_.translation_key().empty();
    if (choosing_ >= 0) return draw_hints(c, {{"Cross", "Choose"}, {"Circle", "Back"}});
    std::vector<std::pair<std::string, std::string>> hints;
    if (l.kind == Kind::Choice || l.kind == Kind::Slider || l.kind == Kind::Switch) hints.push_back({"Left/Right", "Change"});
    if (l.kind == Kind::Choice) hints.push_back({"Cross", "List"});
    if (which == kServer) hints.push_back({"Cross", "Address"});
    if (which == kReset) hints.push_back({"Cross", "Put back"});
    if (which == kServer && !settings_.now.server.empty()) hints.push_back({"Square", "Remove"});
    if (which == kTranslate) hints.push_back({"Triangle", "Key or email"});
    if (which == kTranslate && has_key) hints.push_back({"Square", Translation::is_email(settings_.translation_key()) ? "Remove the email" : "Remove the key"});
    hints.push_back({"L1/R1", "Page"});
    hints.push_back({"Circle", "Back"});
    draw_hints(c, hints);
}

}  // namespace app
