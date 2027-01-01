// The screens of the application: home, search, title, menu. Platform independent: it
// is told which buttons were pressed and draws into a canvas.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "app/browse.h"
#include "app/button.h"
#include "app/experience.h"
#include "app/player_view.h"
#include "app/films.h"
#include "app/source_menu.h"
#include "app/settings.h"
#include "app/stage.h"
#include "app/taste.h"
#include "stremio/library.h"
#include "ui/canvas.h"
#include "ui/image_loader.h"
#include "ui/theme.h"

namespace app {

class Shell {
public:
    // What the shell cannot do itself.
    struct Action {
        enum class Kind { None, AskSearch, AskAddress, ReadAddress, AskServer, AskKey, AskFilm, Play, Tests, Exit } kind = Kind::None;
        stremio::Stream stream;  // Play
        std::string title;       // Play: for the player's screen
        uint64_t start_ms = 0;   // Play
        bool others = false;     // Play: play_another() has one
        bool by_itself = false;  // Play: it may be left for that without asking
        bool again = false;      // Play: it comes after one that was left
        FilmAbout about;         // Play
    };

    Shell(stremio::Library& library, ui::Images& images, const ui::Font& font, KeptSettings& settings, std::string version)
        : library_(library), images_(images), font_(font), settings_(settings), version_(std::move(version)) {}

    void start() {
        if (settings_.now.torrents) library_.set_torrents(true);
        if (!settings_.now.server.empty()) library_.set_server(settings_.now.server);
        library_.load_board();
    }
    // `held`: it is still down since the last time.
    void press(Button button, bool held = false);
    Action take_action();
    // The film of the last Play was seen to its end: goes to the next episode, if any.
    void finished();
    // The last Play did not start, and the user wants the next best source.
    // After play() said that it wants another source. `at_ms`: where the film goes on, below 0:
    // where it would begin. `by_itself`: nobody asked for it.
    void play_another(int64_t at_ms = -1, bool by_itself = false);
    // Those the title that plays can go on with. More may have come since it began.
    std::vector<SourceChoice> sources() const;
    // Goes on with one of them.
    void play_source(const std::string& url, uint64_t at_ms);
    // What became of the last Play: for the next suggestion.
    void played(const Outcome& outcome);
    void set_experience(std::unique_ptr<Experience> experience) { experience_ = std::move(experience); }
    // Whether there are subtitles in the language of the settings; `good`: there are.
    std::string about_subtitles(bool& good) const;
    void set_taste(std::unique_ptr<Taste> taste) { taste_ = std::move(taste); }
    // Where films that are files may be. Without it there is no such screen content.
    void set_films(std::unique_ptr<Films> films) { films_ = std::move(films); }
    // Of the file that is being played.
    // Where the stream is that is being played.
    void playing_at(uint64_t ms, uint64_t length_ms);
    void film_at(const std::string& path, uint64_t ms, uint64_t length_ms, bool now);
    // Shown in the settings: where the data is, when that is worth a warning.
    void set_data_note(const std::string& text) { data_note_ = text; }
    // The text the user typed for AskSearch.
    void search(const std::string& query);
    // The same for AskFilm; "" for all films.
    void search_films(const std::string& query);
    // The address of an add-on: typed for AskAddress, or from the file for ReadAddress.
    void check_addon(const std::string& address);
    // The address of the streaming server, typed for AskServer; "" for none.
    void set_server(const std::string& address);
    // The key for the translation, typed for AskKey; "" for none.
    void set_translation_key(const std::string& key);
    // A line at the bottom until the next button.
    void show_message(const std::string& text);

    // Takes over new content and moves what is moving. True when a drawing is needed.
    bool update(uint64_t now_us);
    void draw(ui::Canvas& canvas);

private:
    enum class Screen { Home, Discover, Search, History, Library, Title, Addons, Addon, Account, Settings, Films };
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
        int above() const;  // pixels of the rows before the one with the focus
        int& focused_column() { return column[visible[static_cast<size_t>(row)]]; }
    };

    // Many titles below each other, and what narrows them.
    struct Grid {
        Browse titles;
        int at = 0;  // title
        double scroll = 0;
        bool on_filters = false, choosing = false;
        int filter = 0, option = 0;
        size_t asked = 0;  // titles there were when the next page was asked for
        int by_itself = 0;  // pages nobody moved for
    };
    bool shows_grid() const { return screen_ == Screen::Discover || screen_ == Screen::Search || keeps(); }
    bool keeps() const { return screen_ == Screen::Library || screen_ == Screen::History; }
    Grid& grid() { return screen_ == Screen::Search ? found_ : screen_ == Screen::Library ? saved_ : screen_ == Screen::History ? history_ : discover_; }
    static void take_titles(Grid& grid, std::shared_ptr<const stremio::Catalogs> content);  // with the focus on the same one
    void open_discover();
    void press_grid(Button button);
    void narrow(int option);  // of the filter with the focus
    void ask_for_page();
    void new_titles(Grid& grid);  // the focus to the first
    std::string filter_name(const Filter& filter) const;
    std::string filter_value(const Filter& filter, int option) const;
    void draw_grid(ui::Canvas& c);
    void draw_filters(ui::Canvas& c);
    void draw_choice(ui::Canvas& c);
    void draw_poster(ui::Canvas& c, const stremio::Item& item, int x, int top, bool here);
    void draw_wide(ui::Canvas& c, const stremio::Item& item, int x, int top, bool here);  // of an unfinished title
    // The picture, which fades in when it was waited for. False while it is not there.
    struct Place {
        double x = 0, y = 0, w = 0, h = 0;
    };
    bool picture(ui::Canvas& c, const std::string& url, int x, int y, int w, int h);
    // The one with the focus: it stands out. Fills `place` with where it is now.
    bool picture(ui::Canvas& c, const std::string& url, int x, int y, int w, int h, bool here, Place& place);
    bool shown(ui::Canvas& c, const std::string& url, int w, int h, const Place& at);  // `w` x `h`: how it is kept
    static void draw_seen(ui::Canvas& c, const Place& at, int percent);
    // The name as a picture, or else written. It stands on `bottom`.
    void draw_name(ui::Canvas& c, const std::string& name, const std::string& logo, int x, int bottom, int width, int high, int size, int lines);
    // Around what has the focus: glides there from where it was drawn last.
    void place_focus(int x, int y, int w, int h);
    void focus_frame(ui::Canvas& c, int radius = 22, int edge = 5);
    void follow_motion(double step);

    void take_content();
    // The lists with what is known about their titles, and with suggestions.
    void take_lists();
    static void take_rows(Rows& rows, std::shared_ptr<const stremio::Catalogs> content);
    void ask_for_rows();
    void press_rows(Rows& rows, Button button);
    void forget(const stremio::Item& item);  // out of the library or the history, once that is sure
    void press_title(Button button);
    void play(bool from_start);
    int suggestion(const stremio::Details& of, const std::vector<std::string>& tried) const;  // stream, -1: none
    void name_episode();
    bool shows_rows() const { return screen_ == Screen::Home; }
    // For what cannot be undone: true when the last button asked the same. Else says so.
    bool sure(const std::string& what, const std::string& message);
    bool focus_genre() const;
    bool focus_unfinished() const;  // on a title of the row "Continue watching"
    uint64_t resume_ms() const;     // of what the title page would play
    void open_menu();
    // What was searched for before, or the keyboard when that is nothing.
    void open_search();
    void press_searches(Button button);
    void draw_searches(ui::Canvas& c);
    bool searches_ = false;  // they are shown
    int search_at_ = 0;      // 0: something new
    // Puts a title of a list into the library, or takes it out.
    void keep(const stremio::Item& item);
    void draw_kept(ui::Canvas& c, const Place& at);
    void draw_tile(ui::Canvas& c, const stremio::Item& item, int x, int top, bool here);  // of a kind of films
    void open_genre(const stremio::Item& genre);
    stremio::Row genres();  // that the lists on the first screen have
    std::set<std::string> kept_;         // what is in the library
    std::map<std::string, int> seen_;    // percent
    std::string keeping_;                // it is on its way into the library
    std::vector<stremio::Item> genres_;  // with a title each, which stays
    void press_menu(Button button);
    void press_addons(Button button);
    // See settings_screen.cpp.
    struct SettingLine;
    void open_settings();
    int setting() const;  // with the focus
    SettingLine setting_line(int which) const;
    void set_setting(int which, int to);
    void write_settings();
    void press_settings(Button button);
    void press_account(Button button);
    void press_films(Button button);
    void follow_sign_in(uint64_t now_us);
    void follow_episode(uint64_t now_us);
    int like_the_last() const;  // stream of this episode, -1: none
    void leave_screen();  // for one from the menu
    int addon_lines() const;  // of the screen, with the actions around the add-ons
    // What add-ons there are decides which rows the home screen has.
    void notice_new_rows();
    void open_title(const stremio::Item& item);
    void show_title(const stremio::Item& item, const std::string& video);
    void close_title();
    void load_title_again();
    bool still_down_ = false;  // the button that is handled now  // what did not come
    bool title_failed() const;
    // Rows of the home screen the network did not bring are asked for again by themselves.
    void follow_failures(uint64_t now_us);
    void load_rows_again();
    void find_next_episode();
    const stremio::Video* after_this() const;  // the episode that follows, or null
    void look_ahead(uint64_t now);
    void look_for_subtitles();
    void draw_position(ui::Canvas& c, int top, int height, int first, int room, int count);
    bool move(double& value, double target, double step);

    void draw_rows(ui::Canvas& c, Rows& rows, int top);
    void draw_row(ui::Canvas& c, const stremio::Row& row, int y, int column, double shift, bool focused);
    void draw_title(ui::Canvas& c);
    std::shared_ptr<const ui::Image> backdrop();
    std::string title_facts() const;  // year, length, rating, genres
    std::string backdrop_url() const;
    // The page of a film or a chosen episode: buttons, and titles like it. The list of
    // sources is one of the buttons.
    enum class Choice { Play, FromStart, Sources, Keep };
    std::vector<Choice> choices() const;
    void press_front(Button button);
    void press_streams(Button button);
    void keep_title();  // in the library, or not
    void to_front();    // with the focus on "Play"
    void find_similar();
    void draw_front(ui::Canvas& c);
    void draw_streams(ui::Canvas& c, int y);
    void draw_episodes(ui::Canvas& c, int y);
    void draw_menu(ui::Canvas& c);
    void draw_side(ui::Canvas& c);  // the closed menu
    void draw_hero(ui::Canvas& c);  // about the title with the focus
    int menu_here() const;          // line of the menu this screen belongs to, -1: none
    void draw_addons(ui::Canvas& c);
    void draw_addon(ui::Canvas& c);
    void draw_account(ui::Canvas& c);
    void draw_settings(ui::Canvas& c);
    void draw_films(ui::Canvas& c);
    void draw_heading(ui::Canvas& c, const std::string& title, const std::string& more);
    // A line of a list, `n`-th from the top. Returns the y of its first baseline.
    int draw_line(ui::Canvas& c, int n, bool here, int each = 116);
    void draw_hints(ui::Canvas& c, const std::vector<std::pair<std::string, std::string>>& hints, int left = ui::kMargin);

    // The title page shows episodes until one is chosen; everything else has streams.
    bool shows_episodes() const;
    bool title_ready() const;  // the content belongs to what was asked for
    std::vector<const stremio::Video*> episodes() const;  // of the chosen season

    stremio::Library& library_;
    ui::Images& images_;
    const ui::Font& font_;
    KeptSettings& settings_;
    const std::string version_;

    Screen screen_ = Screen::Home, came_from_ = Screen::Home;
    Rows home_;
    Grid discover_, found_, history_, saved_;  // `found_`: by a search
    bool discover_wanted_ = false;  // it was opened once
    Stage stage_;
    std::string query_;
    bool searching_ = false;
    uint32_t version_seen_ = 0;
    int asked_from_ = -1, asked_to_ = -1;
    std::string rows_known_;  // names of the rows `asked_` is about

    stremio::Item title_;
    std::shared_ptr<const stremio::Details> details_;
    std::string episode_;         // id of the chosen one
    std::string episode_name_;
    std::vector<stremio::Item> before_;  // titles that led to this one
    bool sources_open_ = false, on_similar_ = false;
    int choice_at_ = 0, similar_at_ = 0;
    double similar_shift_ = 0;
    std::vector<stremio::Item> similar_;
    std::shared_ptr<const stremio::Catalogs> similar_from_;
    std::string similar_to_;
    std::vector<int> seasons_;
    size_t season_ = 0;
    int episode_at_ = 0, stream_at_ = 0;
    bool episode_found_ = false;  // the one after the last that was seen, or the user moved
    uint64_t again_at_us_ = 0, pressed_at_us_ = 0, now_us_ = 0;
    int again_tries_ = 0;
    bool stream_chosen_ = false;  // by the user; until then the one played last time

    std::shared_ptr<const stremio::Addons> addons_;
    std::shared_ptr<const stremio::AddonPage> addon_;
    int addon_at_ = 0;
    int setting_page_ = 0, setting_at_ = 0;
    int choosing_ = -1;  // in the list of what this setting can be, -1: not there
    bool setting_slides_ = false;  // changed since the last update()
    uint64_t save_at_us_ = 0;      // 0: everything is written
    bool installing_ = false;

    // "Play" came before the sources did: it is done once they are there.
    enum class Wanted { No, Play, FromStart } wanted_ = Wanted::No;
    uint64_t wanted_since_us_ = 0;  // a source could be played, 0: not yet
    void follow_wanted(uint64_t now_us);

    int changes_ = 0;            // of the source, without a button
    bool ours_ = false;          // the one that plays was suggested, not picked by the user
    std::map<std::string, Outcome> tested_;  // by address, since the start of the application
    int suggested_ = -1;         // stream, -1: none
    std::vector<std::string> tried_;  // addresses of this title that did not start
    bool from_start_ = false;    // the last Play
    std::string data_note_;
    std::unique_ptr<Experience> experience_;
    std::unique_ptr<Taste> taste_;
    // What the content of home_, history_ and saved_ was made from.
    std::shared_ptr<const stremio::Catalogs> made_board_, made_history_, made_library_;
    bool taste_changed_ = false;
    std::unique_ptr<Films> films_;
    int film_at_ = 0;
    stremio::Stream played_;     // last
    bool going_on_ = false;      // the next episode plays by itself, at
    std::string languages_for_;   // the video whose languages were asked for
    std::string ahead_;           // the unfinished title with the focus
    uint64_t ahead_since_us_ = 0;
    std::map<std::string, uint64_t> asked_ahead_;  // when its sources were last asked for
    std::string ahead_after_;     // the episode whose successor was asked for
    uint64_t next_at_us_ = 0;    // 0: its streams are not there yet
    uint64_t seconds_told_ = 0;
    int in_a_row_ = 0;           // episodes since the last button
    std::string sure_, sure_before_;  // what the last buttons asked to confirm

    std::shared_ptr<const stremio::Account> account_;
    bool version_known_ = false;  // account_ is not the one of the start
    std::string code_;  // on the screen
    uint64_t code_since_us_ = 0, checked_at_us_ = 0;

    Place frame_, frame_off_;  // where it was drawn, and how far that was from where it belongs
    double grown_ = 1;   // the picture with the focus, 0: as large as the others
    bool frame_there_ = false, frame_drawn_ = false, frame_starts_ = false;
    Screen moved_on_ = Screen::Home, entered_ = Screen::Home;
    double enter_ = 0;      // a new screen comes up from below: pixels to go
    double menu_away_ = 0;  // the same for the menu, from the side
    std::map<std::string, uint64_t> arriving_;  // pictures: 0 while they are waited for, then since when
    bool fading_ = false;

    bool menu_ = false;
    int menu_at_ = 0;
    std::string message_;
    Action action_;
    bool dirty_ = true;
    uint64_t moved_at_us_ = 0;
};

}  // namespace app
