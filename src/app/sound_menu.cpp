#include "app/sound_menu.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "app/player_view.h"
#include "app/subtitle_menu.h"
#include "ui/theme.h"
#include "ui/words.h"

namespace app {
using namespace ui;

int sound_in(const std::vector<player::Track>& tracks, const std::string& language, int usual) {
    const auto fits = [&](size_t n) { return tracks[n].supported && language_name(tracks[n].language) == language; };
    if (language.empty() || (usual >= 0 && static_cast<size_t>(usual) < tracks.size() && fits(static_cast<size_t>(usual)))) return usual;
    for (size_t n = 0; n < tracks.size(); ++n)
        if (fits(n)) return static_cast<int>(n);
    return usual;
}

std::string made_in(const std::vector<std::string>& countries) {
    static constexpr const char* kSpoken[][2] = {
        {"United States", "English"}, {"United Kingdom", "English"}, {"Australia", "English"}, {"New Zealand", "English"}, {"Ireland", "English"},
        {"France", "French"}, {"Germany", "German"}, {"Austria", "German"}, {"Italy", "Italian"}, {"Spain", "Spanish"}, {"Mexico", "Spanish"}, {"Argentina", "Spanish"}, {"Colombia", "Spanish"}, {"Chile", "Spanish"},
        {"Portugal", "Portuguese"}, {"Brazil", "Portuguese"}, {"Netherlands", "Dutch"}, {"Japan", "Japanese"}, {"South Korea", "Korean"}, {"China", "Chinese"}, {"Taiwan", "Chinese"},
        {"Turkey", "Turkish"}, {"Russia", "Russian"}, {"Poland", "Polish"}, {"Sweden", "Swedish"}, {"Denmark", "Danish"}, {"Norway", "Norwegian"}, {"Finland", "Finnish"}, {"Iran", "Persian"}, {"Thailand", "Thai"},
        {"Egypt", "Arabic"}, {"Morocco", "Arabic"}, {"Algeria", "Arabic"}, {"Tunisia", "Arabic"}, {"Syria", "Arabic"}, {"Lebanon", "Arabic"}, {"Saudi Arabia", "Arabic"}};
    std::string found;
    for (const auto& country : countries)
        for (const auto& [name, language] : kSpoken) {
            if (country != name) continue;
            if (found.empty()) found = language;
            // American films are made in many places; with others first it may be either.
            else if (found != language) return found == "English" ? found : "";
        }
    return found;
}

std::string delay_text(int ms) {
    if (ms == 0) return "0 s";
    char text[32];
    std::snprintf(text, sizeof text, "%c%d.%02d s", ms < 0 ? '-' : '+', std::abs(ms) / 1000, std::abs(ms) % 1000 / 10);
    return text;
}

void SoundMenu::open(std::vector<Track> tracks, int chosen) {
    tracks_ = std::move(tracks);
    chosen_ = chosen;
    at_ = std::clamp(chosen, 0, std::max(0, static_cast<int>(tracks_.size()) - 1));
    open_ = true;
}

SoundMenu::Result SoundMenu::press(Button button, int& delay_ms) {
    if (!open_) return Result::None;
    const int count = static_cast<int>(tracks_.size());
    const auto delay = [&](int step) {
        const int before = delay_ms;
        delay_ms = std::clamp(delay_ms + step, -kMostDelay, kMostDelay);
        return delay_ms == before ? Result::None : Result::Delay;
    };
    switch (button) {
        case Button::Up: at_ = count ? (at_ + count - 1) % count : 0; break;
        case Button::Down: at_ = count ? (at_ + 1) % count : 0; break;
        case Button::Left: return delay(-kSmallStep);
        case Button::Right: return delay(kSmallStep);
        case Button::L1: return delay(-kLargeStep);
        case Button::R1: return delay(kLargeStep);
        case Button::Cross:
            if (at_ >= count || at_ == chosen_ || !tracks_[static_cast<size_t>(at_)].supported) break;
            chosen_ = at_;
            return Result::Chosen;
        case Button::Circle:
        case Button::Square: open_ = false; break;
        default: break;
    }
    return Result::None;
}

void SoundMenu::draw(Canvas& c, const Font& font, int delay_ms) const {
    constexpr int kX = SubtitleMenu::kX, kY = SubtitleMenu::kY, kWidth = SubtitleMenu::kWidth, kHeight = SubtitleMenu::kHeight;
    constexpr int kLine = 52, kLines = 7, right = kX + kWidth - 32;
    if (ui::arabic()) c.mirror(kX, kWidth);
    c.clip(kX, kY, kWidth, kHeight);
    c.rect(kX, kY, kWidth, kHeight, kBackground);
    c.text(font, kX + 32, kY + 56, 34, kText, ui::tr("Sound"));
    const int count = static_cast<int>(tracks_.size());
    if (count == 0) c.text(font, kX + 32, kY + 126, 24, kMuted, ui::tr("None in this film"));
    const int first = std::clamp(at_ - kLines / 2, 0, std::max(0, count - kLines));
    for (int i = first; i < std::min(count, first + kLines); ++i) {
        const Track& t = tracks_[static_cast<size_t>(i)];
        const int y = kY + 92 + (i - first) * kLine;
        if (i == at_) {
            c.rect(kX, y, kWidth, kLine - 4, kCardFocus);
            c.rect(kX, y, 6, kLine - 4, kAccent);
        }
        if (i == chosen_) c.rect(kX + 18, y + 18, 12, 12, kGood);
        c.text(font, kX + 44, y + 33, 24, !t.supported ? kFaint : i == at_ ? kText : kMuted,
               ui::line_start() + std::to_string(i + 1) + ui::line_start() + ".  " + t.name + (t.supported ? "" : ui::line_start() + ": " + ui::tr("not supported")), right);
    }
    const std::string delay = ui::tr(delay_text(delay_ms));
    c.text(font, kX + 32, kY + 506, 30, kText, ui::tr("Delay of the sound"));
    c.text(font, right - Canvas::measure(font, 30, delay), kY + 506, 30, delay_ms ? kBusy : kText, delay);
    c.text(font, kX + 32, kY + 546, 22, kMuted, ui::tr("More when the sound is early, less when it is late. Kept for every film."), right);
    int x = kX + 32;
    const std::pair<const char*, const char*> hints[] = {{"Left/Right", "0.02 s"}, {"L1/R1", "0.2 s"}, {"Cross", "Choose"}, {"Circle", "Close"}};
    for (const auto& [button, meaning] : hints) {
        x = c.text(font, x, kY + kHeight - 28, 22, kText, ui::tr(button));
        x = c.text(font, x + 8, kY + kHeight - 28, 22, kMuted, ui::tr(meaning)) + 28;
    }
    c.no_clip();
    c.no_mirror();
}

}  // namespace app
