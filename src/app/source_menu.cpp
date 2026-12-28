#include "app/source_menu.h"

#include <algorithm>

#include "app/subtitle_menu.h"
#include "ui/theme.h"
#include "ui/words.h"

namespace app {
using namespace ui;
namespace {
constexpr int kRows = 6, kRow = 80;
}

void SourceMenu::open(std::vector<SourceChoice> all, const std::string& playing, bool leave) {
    all_ = std::move(all);
    playing_ = playing;
    at_ = 0;
    for (size_t i = 0; i < all_.size(); ++i)
        if (all_[i].url == playing) at_ = static_cast<int>(i);
    for (size_t i = 0; leave && i < all_.size(); ++i)
        if (all_[i].suggested) at_ = static_cast<int>(i);
    open_ = true;
}

bool SourceMenu::press(Button button) {
    if (!open_) return false;
    const int count = static_cast<int>(all_.size());
    switch (button) {
        case Button::Up: at_ = count ? (at_ + count - 1) % count : 0; break;
        case Button::Down: at_ = count ? (at_ + 1) % count : 0; break;
        case Button::L1: at_ = std::max(0, at_ - kRows); break;
        case Button::R1: at_ = std::clamp(at_ + kRows, 0, std::max(0, count - 1)); break;
        case Button::Cross:
            if (count == 0) return false;
            open_ = false;  // also with the one that plays: it goes on
            return chosen() != playing_;
        case Button::Circle: open_ = false; break;
        default: break;
    }
    return false;
}

void SourceMenu::draw(Canvas& c, const Font& font) const {
    constexpr int kX = SubtitleMenu::kX, kY = SubtitleMenu::kY, kWidth = SubtitleMenu::kWidth, kHeight = SubtitleMenu::kHeight;
    constexpr int right = kX + kWidth - 32, left = kX + 44;
    if (arabic()) c.mirror(kX, kWidth);
    c.clip(kX, kY, kWidth, kHeight);
    c.rect(kX, kY, kWidth, kHeight, kBackground);
    c.text(font, kX + 32, kY + 56, 34, kText, tr("Sources"));
    const int count = static_cast<int>(all_.size()), first = std::clamp(at_ - kRows / 2, 0, std::max(0, count - kRows));
    const std::string place = count ? line_start() + std::to_string(at_ + 1) + "/" + std::to_string(count) : tr("None for this film");
    c.text(font, right - Canvas::measure(font, 22, place), kY + 54, 22, kMuted, place);
    for (int i = first; i < std::min(count, first + kRows); ++i) {
        const SourceChoice& s = all_[static_cast<size_t>(i)];
        const bool here = i == at_, plays = s.url == playing_;
        const int y = kY + 84 + (i - first) * kRow;
        c.rect(kX, y, kWidth, kRow - 6, here ? kCardFocus : kCard);
        if (here) c.rect(kX, y, 6, kRow - 6, kAccent);
        if (plays) c.rect(kX + 18, y + 18, 12, 12, kGood);
        const int addon = right - Canvas::measure(font, 20, s.addon);
        c.text(font, addon, y + 30, 20, kMuted, s.addon);
        c.text(font, left, y + 30, 24, here || plays ? kText : kMuted, s.name, addon - 20);
        const std::string note = plays ? tr("Plays now") : s.suggested ? tr("Recommended") : s.tested;
        const int note_x = note.empty() ? right : right - Canvas::measure(font, 20, note);
        c.text(font, note_x, y + 60, 20, plays || s.suggested || s.did_well ? kGood : kBad, note);
        c.text(font, left, y + 60, 20, here ? kText : kMuted, s.facts, note_x - 20);
    }
    int x = kX + 32;
    const std::pair<const char*, const char*> hints[] = {{"Cross", "Go on with this one"}, {"L1/R1", "6 lines"}, {"Circle", "Close"}};
    for (const auto& [button, meaning] : hints) {
        x = c.text(font, x, kY + kHeight - 28, 22, kText, tr(button));
        x = c.text(font, x + 8, kY + kHeight - 28, 22, kMuted, tr(meaning)) + 32;
    }
    c.no_clip();
    c.no_mirror();
}

}  // namespace app
