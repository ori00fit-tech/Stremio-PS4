// What the player shows besides the picture. Platform independent.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "player/pgs.h"
#include "ui/canvas.h"

namespace app {

struct PlayerBar {
    std::string title;
    uint64_t position_ms = 0, duration_ms = 0;
    bool paused = false, seeking = false;  // `seeking`: the position is where it will go
    std::string note;                      // "Buffering..."
    std::string sound, subtitles;          // names of what is chosen
};
constexpr int kPlayerBar = 190;

// Covers the lowest kPlayerBar rows completely.
void draw_player_bar(ui::Canvas& c, const ui::Font& font, const PlayerBar& bar);
// A page without a picture: while opening, and after an error.
void draw_player_page(ui::Canvas& c, const ui::Font& font, const std::string& title, const std::string& text,
                      const std::string& detail, bool error);

// `percent`: of the usual size.
// Draws lines of text at the bottom or `top` of the area, wrapped to its width.
void draw_subtitle(ui::Canvas& canvas, const ui::Font& font, const std::string& text, int x, int y, int width,
                   int height, int percent = 100, bool top = false);
// `bottom`: nothing goes below it.
void draw_subtitle_picture(ui::Canvas& canvas, const player::SubtitlePicture& picture, int bottom);

// "ara" and "ar" are Arabic. Codes without a name here stay as they are.
std::string language_name(const std::string& code);
// The names it knows, by the alphabet.
std::vector<std::string> language_names();

}  // namespace app
