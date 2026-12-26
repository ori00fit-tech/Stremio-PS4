// The screens of the application: home, search, title, menu. Platform independent: it
// is told which buttons were pressed and draws into a canvas.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "app/button.h"
#include "stremio/library.h"
#include "ui/canvas.h"
#include "ui/image_loader.h"

namespace app {

class Shell {
public:
    // What the shell cannot do itself.
    struct Action {
        enum class Kind { None, AskSearch, Play, Tests, Exit } kind = Kind::None;
        stremio::Stream stream;  // Play
        std::string title;       // Play: for the player's screen
        uint64_t start_ms = 0;   // Play
    };

    Shell(stremio::Library& library, ui::Images& images, const ui::Font& font, std::string version)
        : library_(library), images_(images), font_(font), version_(std::move(version)) {}

    void start() { library_.load_board(); }
    void press(Button button);
    Action take_action();
    // The film of the last Play was seen to its end: goes to the next episode, if any.
    void finished();
    // The text the user typed for AskSearch.
    void search(const std::string& query);
    // A line at the bottom until the next button.
    void show_message(const std::string& text);

    // Takes over new content and moves what is moving. True when a drawing is needed.
    bool update(uint64_t now_us);
    void draw(ui::Canvas& canvas);

private:
    enum class Screen { Home, Search, History, Title };
    // A list of rows with posters: where the focus is and what is in view.
    struct Rows {
        std::shared_ptr<const stremio::Catalogs> content;
        std::vector<size_t> visible;  // rows of `content` that are shown
        int row = 0;
        std::vector<int> column;  // by row of `content`
        double scroll = 0, target = 0;
        std::vector<double> shift;  // horizontal, by row of `content`
        std::vector<double> shift_target;
        bool touched = false;  // the user has moved: rows no longer change under the focus

        const stremio::Item* focused() const;
        int& focused_column() { return column[visible[static_cast<size_t>(row)]]; }
    };

    void take_content();
    static void take_rows(Rows& rows, std::shared_ptr<const stremio::Catalogs> content);
    void ask_for_rows();
    void press_rows(Rows& rows, Button button);
    void press_title(Button button);
    void play(bool from_start);
    void name_episode();
    Rows& rows() { return screen_ == Screen::Search ? search_ : screen_ == Screen::History ? history_ : home_; }
    bool focus_unfinished() const;  // on a title of the row "Continue watching"
    uint64_t resume_ms() const;     // of what the title page would play
    void press_menu(Button button);
    void open_title(const stremio::Item& item);
    void close_title();
    bool move(double& value, double target, double step);

    void draw_rows(ui::Canvas& c, Rows& rows, int top);
    void draw_row(ui::Canvas& c, const stremio::Row& row, int y, int column, double shift, bool focused);
    void draw_title(ui::Canvas& c);
    void draw_streams(ui::Canvas& c, int y);
    void draw_episodes(ui::Canvas& c, int y);
    void draw_menu(ui::Canvas& c);
    void draw_hints(ui::Canvas& c, const std::vector<std::pair<std::string, std::string>>& hints);

    // The title page shows episodes until one is chosen; everything else has streams.
    bool shows_episodes() const;
    bool title_ready() const;  // the content belongs to what was asked for
    std::vector<const stremio::Video*> episodes() const;  // of the chosen season

    stremio::Library& library_;
    ui::Images& images_;
    const ui::Font& font_;
    const std::string version_;

    Screen screen_ = Screen::Home, came_from_ = Screen::Home;
    Rows home_, search_, history_;
    std::string query_;
    bool searching_ = false;
    uint32_t version_seen_ = 0;
    int asked_from_ = -1, asked_to_ = -1;

    stremio::Item title_;
    std::shared_ptr<const stremio::Details> details_;
    std::string episode_;         // id of the chosen one
    std::string episode_name_;
    std::vector<int> seasons_;
    size_t season_ = 0;
    int episode_at_ = 0, stream_at_ = 0;
    bool stream_chosen_ = false;  // by the user; until then the one played last time

    bool menu_ = false;
    int menu_at_ = 0;
    std::string message_;
    Action action_;
    bool dirty_ = true;
    uint64_t moved_at_us_ = 0;
};

}  // namespace app
