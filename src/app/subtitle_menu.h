// The choice of subtitles over a playing film: languages on the left, what there is in
// the chosen one on the right. Platform independent.
#pragma once

#include <string>
#include <vector>

#include "app/button.h"
#include "app/settings.h"
#include "ui/canvas.h"

namespace app {

struct SubtitleChoice {
    enum class Kind { Off, Track, File } kind = Kind::Off;
    int track = -1;        // Track: number in the film
    std::string url;       // File
    std::string language;  // its name
    std::string label;     // where it comes from
    int match = 0;         // File: see stremio::release_match()
    bool machine = false;  // in English, and translated while it is shown
    bool text = true;      // Track: not drawn as pictures

    bool same(const SubtitleChoice& o) const { return kind == o.kind && track == o.track && url == o.url && machine == o.machine; }
};

// The first one worth taking without asking, or null: tracks for foreign parts only
// ("forced") are not, nor what a machine translates.
const SubtitleChoice* choice_for(const std::vector<SubtitleChoice>& choices, const std::string& language);

// The English ones that a machine should translate, or null.
const SubtitleChoice* worth_translating(const std::vector<SubtitleChoice>& choices);

class SubtitleMenu {
public:
    static constexpr int kX = 964, kY = 48, kWidth = 860, kHeight = 640;
    static constexpr int kDelayStep = 250, kMostDelay = 60 * 1000;  // ms

    // Without "off", which is always there. The focus stays where it is.
    void set_choices(std::vector<SubtitleChoice> choices, bool more_to_come);
    const std::vector<SubtitleChoice>& choices() const { return choices_; }
    // `chosen` is what is shown now; its language comes first.
    void open(const SubtitleChoice& chosen);
    bool is_open() const { return open_; }
    void close() { open_ = false; }
    void set_chosen(const SubtitleChoice& chosen) { chosen_ = chosen; }

    enum class Result { None, Chosen, Size, Delay };
    // Chosen: see chosen(). The others changed what was passed in.
    Result press(Button button, Settings& settings, int& delay_ms);
    const SubtitleChoice& chosen() const { return chosen_; }

    void draw(ui::Canvas& canvas, const ui::Font& font, const Settings& settings, int delay_ms) const;

private:
    void sort_languages();
    std::vector<const SubtitleChoice*> of_language() const;  // of the focused one

    std::vector<SubtitleChoice> choices_;
    std::vector<std::string> languages_;  // the first is "", off
    SubtitleChoice chosen_;
    std::string first_;  // language at the top
    bool open_ = false, more_to_come_ = false, in_files_ = false;
    int language_at_ = 0, file_at_ = 0;
};

}  // namespace app
