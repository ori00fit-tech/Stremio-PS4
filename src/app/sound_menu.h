// The choice of sound over a playing film, and how much later it is heard. Has the place
// and size of SubtitleMenu. Platform independent.
#pragma once

#include <string>
#include <vector>

#include "app/button.h"
#include "player/demuxer.h"
#include "ui/canvas.h"

namespace app {

class SoundMenu {
public:
    static constexpr int kSmallStep = 20, kLargeStep = 200, kMostDelay = 2000;  // ms

    struct Track {
        std::string name;
        bool supported = false;
    };
    // `chosen`: number of the track that is heard, -1 for none.
    void open(std::vector<Track> tracks, int chosen);
    bool is_open() const { return open_; }
    void close() { open_ = false; }

    enum class Result { None, Chosen, Delay };
    // Chosen: see chosen(). Delay: `delay_ms` is another one.
    Result press(Button button, int& delay_ms);
    int chosen() const { return chosen_; }

    void draw(ui::Canvas& canvas, const ui::Font& font, int delay_ms) const;

private:
    std::vector<Track> tracks_;
    bool open_ = false;
    int at_ = 0, chosen_ = -1;
};

// The track to begin with: `usual`, unless only another one is in this language, a name as
// language_name() gives it.
int sound_in(const std::vector<player::Track>& tracks, const std::string& language, int usual);

// The language of films from there, "" when that is not sure.
std::string made_in(const std::vector<std::string>& countries);

// "+0.20 s"; "0 s" for none.
std::string delay_text(int ms);

}  // namespace app
