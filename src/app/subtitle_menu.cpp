#include "app/subtitle_menu.h"

#include <algorithm>
#include <cctype>
#include <cstdio>

#include "stremio/release.h"
#include "ui/theme.h"
#include "ui/words.h"

namespace app {
using namespace ui;
namespace {
constexpr int kLanguages = 300, kLineHeight = 52, kLines = 9, kListTop = 92;

bool is_forced(const std::string& label) {
    std::string low = label;
    std::transform(low.begin(), low.end(), low.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return low.find("forced") != std::string::npos;
}
}  // namespace

const SubtitleChoice* choice_for(const std::vector<SubtitleChoice>& choices, const std::string& language) {
    if (language.empty()) return nullptr;
    for (const auto& c : choices)
        if (c.language == language && !c.machine && !is_forced(c.label)) return &c;
    return nullptr;
}

const SubtitleChoice* worth_translating(const std::vector<SubtitleChoice>& choices) {
    // A file of this very release: its lines are all known at once, for few requests.
    // A track has the right times, but its lines come with the film.
    const SubtitleChoice *track = nullptr, *file = nullptr;
    bool drawn = false;
    for (const auto& c : choices) {
        if (!choice_for({c}, "English")) continue;
        if (c.kind == SubtitleChoice::Kind::Track) {
            if (c.text && !track) track = &c;
            drawn |= !c.text;
        }
        if (c.kind == SubtitleChoice::Kind::File && c.match > stremio::kWrongEpisode && (!file || c.match > file->match)) file = &c;
    }
    if (file && file->match >= stremio::kSameRelease) return file;
    if (track) return track;
    return file && (!drawn || file->match >= 0) ? file : nullptr;
}

void SubtitleMenu::sort_languages() {
    languages_.clear();
    for (const auto& c : choices_)
        if (std::find(languages_.begin(), languages_.end(), c.language) == languages_.end()) languages_.push_back(c.language);
    std::sort(languages_.begin(), languages_.end(), [this](const auto& a, const auto& b) {
        return (a == first_) != (b == first_) ? a == first_ : a < b;
    });
    languages_.insert(languages_.begin(), "");
}

std::vector<const SubtitleChoice*> SubtitleMenu::of_language() const {
    std::vector<const SubtitleChoice*> list;
    if (language_at_ > 0)
        for (const auto& c : choices_)
            if (c.language == languages_[static_cast<size_t>(language_at_)]) list.push_back(&c);
    return list;
}

void SubtitleMenu::set_choices(std::vector<SubtitleChoice> choices, bool more_to_come) {
    const std::string language = languages_.empty() ? "" : languages_[static_cast<size_t>(language_at_)];
    const auto before = of_language();
    const SubtitleChoice focused = before.empty() ? SubtitleChoice{} : *before[static_cast<size_t>(file_at_)];
    choices_ = std::move(choices);
    more_to_come_ = more_to_come;
    sort_languages();
    const auto at = std::find(languages_.begin(), languages_.end(), language);
    language_at_ = at == languages_.end() ? 0 : static_cast<int>(at - languages_.begin());
    file_at_ = 0;
    const auto files = of_language();
    for (size_t i = 0; i < files.size(); ++i)
        if (files[i]->same(focused)) file_at_ = static_cast<int>(i);
    if (files.empty()) in_files_ = false;
}

void SubtitleMenu::open(const SubtitleChoice& chosen) {
    chosen_ = chosen;
    if (chosen.kind != SubtitleChoice::Kind::Off) first_ = chosen.language;
    sort_languages();
    const auto at = std::find(languages_.begin(), languages_.end(), chosen.language);
    language_at_ = at == languages_.end() ? 0 : static_cast<int>(at - languages_.begin());
    file_at_ = 0;
    const auto files = of_language();
    for (size_t i = 0; i < files.size(); ++i)
        if (files[i]->same(chosen)) file_at_ = static_cast<int>(i);
    in_files_ = !files.empty();
    open_ = true;
}

SubtitleMenu::Result SubtitleMenu::press(Button button, Settings& settings, int& delay_ms) {
    if (!open_) return Result::None;
    // The languages are on the right then.
    if (ui::arabic() && (button == Button::Left || button == Button::Right)) button = button == Button::Left ? Button::Right : Button::Left;
    const auto files = of_language();
    const int count = static_cast<int>(in_files_ ? files.size() : languages_.size());
    int& at = in_files_ ? file_at_ : language_at_;
    switch (button) {
        case Button::Up:
        case Button::Down:
            at = (at + (button == Button::Up ? count - 1 : 1)) % count;
            if (!in_files_) file_at_ = 0;
            break;
        case Button::Left: in_files_ = false; break;
        case Button::Right: in_files_ = !files.empty(); break;
        case Button::Cross:
            chosen_ = files.empty() ? SubtitleChoice{} : *files[static_cast<size_t>(file_at_)];
            return Result::Chosen;
        case Button::Square:
            settings.subtitle_size = next_subtitle_size(settings.subtitle_size, 1);
            return Result::Size;
        case Button::L1:
        case Button::R1:
            delay_ms = std::clamp(delay_ms + (button == Button::L1 ? -kDelayStep : kDelayStep), -kMostDelay, kMostDelay);
            return Result::Delay;
        case Button::Circle:
        case Button::Triangle: open_ = false; break;
        default: break;
    }
    return Result::None;
}

void SubtitleMenu::draw(Canvas& c, const Font& font, const Settings& settings, int delay_ms) const {
    const int right = kX + kWidth;
    if (ui::arabic()) c.mirror(kX, kWidth);
    c.clip(kX, kY, kWidth, kHeight);
    c.rect(kX, kY, kWidth, kHeight, kBackground);
    c.text(font, kX + 32, kY + 56, 34, kText, ui::tr("Subtitles"));
    if (more_to_come_) {
        const std::string text = ui::tr("Asking the add-ons...");
        c.text(font, right - 32 - Canvas::measure(font, 22, text), kY + 54, 22, kBusy, text);
    } else if (choices_.empty()) {
        const std::string text = ui::tr("None for this film");
        c.text(font, right - 32 - Canvas::measure(font, 22, text), kY + 54, 22, kMuted, text);
    }
    // `focus`: the buttons move in this list.
    const auto line = [&](int x, int width, int n, bool here, bool focus, bool on, const std::string& text) {
        const int y = kY + kListTop + n * kLineHeight;
        if (here) c.rect(x, y, width, kLineHeight - 4, focus ? kCardFocus : kCard);
        if (here && focus) c.rect(x, y, 6, kLineHeight - 4, kAccent);
        if (on) c.rect(x + 18, y + 18, 12, 12, kGood);
        c.text(font, x + 44, y + 33, 24, here ? kText : kMuted, text, x + width - 12);
    };
    const auto first = [](int at, size_t count) {
        return std::clamp(at - kLines / 2, 0, std::max(0, static_cast<int>(count) - kLines));
    };
    int from = first(language_at_, languages_.size());
    for (int i = from; i < std::min(static_cast<int>(languages_.size()), from + kLines); ++i) {
        const std::string& name = languages_[static_cast<size_t>(i)];
        line(kX, kLanguages, i - from, i == language_at_, !in_files_, name == chosen_.language, ui::tr(name.empty() ? "Off" : name));
    }
    const auto files = of_language();
    from = first(file_at_, files.size());
    for (int i = from; i < std::min(static_cast<int>(files.size()), from + kLines); ++i) {
        const auto& f = *files[static_cast<size_t>(i)];
        line(kX + kLanguages + 12, kWidth - kLanguages - 12, i - from, i == file_at_, in_files_, f.same(chosen_),
             ui::line_start() + std::to_string(i + 1) + ui::line_start() + ".  " + ui::tr(f.label));
    }
    char delay[32];
    std::snprintf(delay, sizeof delay, "%+d.%02d s", delay_ms / 1000, std::abs(delay_ms) % 1000 / 10);
    if (delay_ms < 0 && delay_ms > -1000) std::snprintf(delay, sizeof delay, "-0.%02d s", -delay_ms / 10);
    int x = kX + 32;
    const int y = kY + kHeight - 28;
    const std::pair<const char*, std::string> hints[] = {{"Cross", "Choose"},
                                                         {"L1/R1", std::string("Delay ") + (delay_ms ? delay : "0 s")},
                                                         {"Square", "Size " + std::to_string(settings.subtitle_size) + "%"},
                                                         {"Circle", "Close"}};
    for (const auto& [button, meaning] : hints) {
        x = c.text(font, x, y, 22, kText, ui::tr(button));
        x = c.text(font, x + 8, y, 22, kMuted, ui::tr(meaning)) + 32;
    }
    c.no_clip();
    c.no_mirror();
}

}  // namespace app
