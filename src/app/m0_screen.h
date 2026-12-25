// Screens of the M0 feasibility build. Platform independent.
#pragma once

#include <string>
#include <vector>

#include "ui/canvas.h"

namespace app {

// Incomplete: nothing failed, but the run does not prove the whole test.
enum class Status { Idle, Running, Pass, Fail, Incomplete };

struct TestCard {
    std::string title;
    Status status = Status::Idle;
    std::vector<std::string> lines;  // details, at most three are shown
};

struct Hint {
    std::string button, action;
};

// Scrolls when there are more cards than fit. `note` appears at the top right.
void draw_home(ui::Canvas& canvas, const ui::Font& font, const std::vector<TestCard>& cards,
               int selected, const std::string& log_path, const std::string& note);

// Draws lines of text at the bottom of `area`, wrapped to its width.
void draw_subtitle(ui::Canvas& canvas, const ui::Font& font, const std::string& text, int x, int y, int width,
                   int height);

constexpr int kPlayerBarHeight = 120;
void draw_player_bar(ui::Canvas& canvas, const ui::Font& font, uint64_t position_ms,
                     uint64_t duration_ms, bool paused, const std::string& stats);

}  // namespace app
