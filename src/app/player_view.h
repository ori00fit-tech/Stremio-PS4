// What the player shows besides the picture. Platform independent.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "app/settings.h"
#include "player/pgs.h"
#include "ui/canvas.h"

namespace app {

struct PlayerBar {
    std::string title;
    uint64_t position_ms = 0, duration_ms = 0;
    bool paused = false, seeking = false;  // `seeking`: the position is where it will go
    std::string note;                      // "Buffering..."
    std::string sound, subtitles;          // names of what is chosen
    int speed = 100;                       // percent
    bool sources = false;                  // there may be others
    std::string chapter;                   // "2/12: Name"
    std::vector<uint64_t> marks;           // ms, where chapters begin
};
constexpr int kPlayerBar = 190;

// What is known about the film, for the pages without a moving picture.
struct FilmAbout {
    std::string name, episode, facts, description;
    std::shared_ptr<const ui::Image> poster, background;  // null: none
    int minutes = 0;  // as its page says, 0: unknown
    std::string id;   // of the title, the same for all episodes; "": none
    std::shared_ptr<const ui::Image> logo;  // its name as a picture, null: none
    std::string language;  // it was made in, "": unknown
};
// Over a film that is paused: all but the lowest kPlayerBar rows.
void draw_paused(ui::Canvas& c, const ui::Font& font, const FilmAbout& about, const PlayerBar& bar);

// How the film is doing, for people who want to know why it stutters.
struct PlayerFacts {
    std::string container, video, sound, subtitles;
    uint32_t width = 0, height = 0;
    uint64_t first_picture_ms = 0;  // after the film was chosen
    double pictures_a_second = 0;  // 0: unknown, as in the others below
    uint64_t kbit_a_second = 0;    // of the pictures that are waiting
    uint64_t ahead_video_ms = 0, ahead_sound_ms = 0, ahead_bytes = 0;
    uint32_t shown = 0, dropped = 0, stalls = 0, recoveries = 0;
    double draw_ms = 0, copy_ms = 0, decode_ms = 0;  // for one picture
    std::string colors;
    bool has_sync = false, paused = false;
    int sync_ms = 0;  // above 0: the picture is late
    int sound_delay_ms = 0;  // as the user wants it
    int speed = 100;         // percent
    uint32_t requests = 0, failures = 0;
    uint64_t bytes = 0;
    std::string torrent;  // instead of the three above
    uint64_t free_application = 0, free_video = 0;  // bytes
};
constexpr int kFactsX = 72, kFactsY = 48, kFactsWidth = 860, kFactsHeight = 500;
// Two columns, a name and what is to be said, in the order of the panel.
std::vector<std::pair<std::string, std::string>> facts_lines(const PlayerFacts& facts);
// "1x", "0.75x", "1.5x"
std::string speed_text(int percent);
// Fills a canvas of the size above.
void draw_player_facts(ui::Canvas& c, const ui::Font& font, const PlayerFacts& facts);

// Over the picture, above the place of subtitles: "Up  Skip the opening".
void draw_skip(ui::Canvas& c, const ui::Font& font, const std::string& what);

// Covers the lowest kPlayerBar rows completely.
void draw_player_bar(ui::Canvas& c, const ui::Font& font, const PlayerBar& bar);
// A page without a picture: while opening, and after an error. `another`: Triangle leads
// to another source.
void draw_player_page(ui::Canvas& c, const ui::Font& font, const std::string& title, const std::string& text,
                      const std::string& detail, bool error, bool another = false, const FilmAbout* about = nullptr);

// `percent`: of the usual size.
// Draws lines of text at the bottom or `top` of the area, wrapped to its width.
void draw_subtitle(ui::Canvas& canvas, const ui::Font& font, const std::string& text, int x, int y, int width,
                   int height, int percent = 100, bool top = false, ui::Color color = 0xFFFFFF, bool box = false);
inline ui::Color subtitle_color(const Settings& s) { return s.subtitle_yellow ? 0xFFE45C : 0xFFFFFF; }
// `bottom`: nothing goes below it.
void draw_subtitle_picture(ui::Canvas& canvas, const player::SubtitlePicture& picture, int bottom);

// "ara" and "ar" are Arabic. Codes without a name here stay as they are.
std::string language_name(const std::string& code);
// The names it knows, by the alphabet.
std::vector<std::string> language_names();

}  // namespace app
