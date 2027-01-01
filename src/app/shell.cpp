#include "app/shell.h"

#include "app/translation.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "app/player_view.h"
#include "app/sound_menu.h"
#include "ui/icons.h"
#include "ui/theme.h"
#include "ui/utf8.h"
#include "ui/words.h"

namespace app {
namespace {

using namespace ui;
using stremio::Progress;

constexpr int kPosterW = 200, kPosterH = 300, kGap = 26;
constexpr int kScreenW = 1920, kScreenH = 1080;
constexpr int kRowTitle = 70, kRowRest = 76;
constexpr int kLogoW = 560, kLogoH = 106;  // on the page of a title, and while it is opened
constexpr int kFocusAway = 8;  // how far out the line around the focus is
constexpr double kStandsOut = 0.07;  // how much larger the picture with the focus is
constexpr uint64_t kBetterUs = 2500 * 1000;  // for a better source than the first, when "Play" waits
constexpr int kWideW = 372, kWideH = 209;  // of unfinished titles
// Of a row: its pictures and all of it.
constexpr int kTileW = 300, kTileH = 128;  // of kinds of films
constexpr size_t kFewestGenres = 4;
// In this order, so that the row does not change while the lists arrive.
const char* const kKinds[] = {"Action", "Comedy", "Drama", "Animation", "Crime", "Thriller", "Horror", "Sci-Fi", "Adventure", "Family", "Fantasy", "Romance", "Mystery", "Documentary", "War", "Western"};
int each_wide(const stremio::Row& row) { return (row.type == stremio::kContinue ? kWideW : row.type == stremio::kGenres ? kTileW : kPosterW) + kGap; }
int high(const stremio::Row& row) { return row.type == stremio::kGenres ? kRowTitle + kTileH + 20 : kRowTitle + (row.type == stremio::kContinue ? kWideH : kPosterH) + kRowRest; }
constexpr double kEnter = 56, kMenuWide = 520;  // pixels a screen and the menu move
constexpr uint64_t kPictureFadeUs = 220 * 1000;
constexpr size_t kMostSuggested = 20;
constexpr uint64_t kAheadMs = 3 * 60 * 1000;  // before the end; the answers are kept for five minutes
constexpr uint64_t kSlidesUs = 600 * 1000;  // longer than a held button needs to repeat
constexpr uint64_t kAheadRestUs = 700 * 1000, kAheadAgainUs = 10ull * 60 * 1000 * 1000;
constexpr int kRowsTop = 420, kFooter = 72;
constexpr int kListTop = 128;  // of the screens with lines instead of pictures
constexpr int kSide = 104, kRowsLeft = 152;  // the closed menu, and what is next to it
constexpr uint64_t kHeldUs = 400 * 1000;     // buttons that come faster are one that is held
constexpr int kListRow = 84, kListGap = 8, kListRows = 5;
constexpr int kEpisodeRow = 122, kEpisodeRows = 4, kThumbW = 216, kThumbH = 122;
constexpr size_t kMostSimilar = 14;
constexpr int kGridTop = 196, kGridRow = kPosterH + 92;
constexpr int kGridColumns = (kScreenW - kRowsLeft - kMargin + kGap) / (kPosterW + kGap);
constexpr int kFilterTop = 82, kFilterHigh = 54, kOptionRow = 54, kOptionRows = 14;
constexpr int kPagesByItself = 5;
// In the order of ui::Icon.
enum MenuLine { kToHome, kToDiscover, kToSearch, kToLibrary, kToHistory, kToAddons, kToAccount, kToSettings, kToFilms, kLoadAgain, kTestScreens, kClose, kMenuCount };
const char* const kMenu[] = {"Home", "Discover", "Search", "Library", "Watch history", "Add-ons", "Account", "Settings", "Films from USB", "Load everything again", "Test screens", "Close the application"};
constexpr int kScreens = kToFilms + 1;  // of the menu; the rest does something
constexpr int kFilmRows = 7, kAddonRows = 7;  // on the screen
constexpr uint64_t kSecondUs = 1000 * 1000, kNextEpisodeUs = 10 * kSecondUs;
constexpr uint64_t kFirstAgainUs = 20 * kSecondUs;  // then twice as long, up to eight times
constexpr int kMostChanges = 3;  // of the source, without a button
constexpr int kMostInARow = 4;  // then somebody has to be there
constexpr uint64_t kCheckCodeUs = 4000 * 1000, kCodeLivesUs = 600ull * 1000 * 1000;

std::string type_name(const std::string& type) {
    if (type == "movie") return "Films";
    if (type == "series") return "Series";
    if (type == "channel") return "Channels";
    if (type == "tv") return "TV";
    return type;
}

// Add-ons use line breaks and symbols freely.
// Symbols and flags that the fonts do not have are left out, with the slashes between them.
std::string one_line(const Font& font, const std::string& text) {
    std::string out;
    bool left_out = false;
    for (size_t i = 0; i < text.size();) {
        const size_t from = i;
        const uint32_t c = ui::next_codepoint(text, i);
        const bool symbol = (c >= 0x2190 && c <= 0x2BFF) || (c >= 0xE000 && c <= 0xF8FF) || (c >= 0xFE00 && c <= 0xFE0F) || c >= 0x1F000;
        if (c == '\r') continue;
        if (symbol && !font.has(c)) {
            left_out = true;
            continue;
        }
        if (c == '\n') {
            out += "  \u00b7  ";
            left_out = false;
            continue;
        }
        if (left_out && c == ' ' && (out.empty() || out.back() == ' ')) continue;
        if (left_out && c == '/') {
            const size_t last = out.find_last_not_of(' ');
            if (last == std::string::npos || out[last] == '/') continue;
        }
        if (c != ' ' && c != '/') left_out = false;
        out.append(text, from, i - from);
    }
    const size_t end = left_out ? out.find_last_not_of(" /") + 1 : out.size();
    return out.substr(0, end);
}

std::string joined(const std::vector<std::string>& parts, const std::string& between) {
    std::string out;
    for (const std::string& part : parts)
        if (!part.empty()) out += (out.empty() ? "" : between) + isolated(part);
    return out;
}

std::string clock_text(uint64_t ms) {
    const unsigned long s = ms / 1000;
    char text[32];
    if (s >= 3600) std::snprintf(text, sizeof text, "%lu:%02lu:%02lu", s / 3600, s / 60 % 60, s % 60);
    else std::snprintf(text, sizeof text, "%lu:%02lu", s / 60, s % 60);
    return text;
}

const char kLocked[] = "The add-ons of your account could not be read yet. Exchange in Account first.";

std::string offers_text(const stremio::Addon& addon) {
    std::vector<std::string> parts;
    for (const auto& o : addon.offers) {
        if (o == "catalog") parts.push_back(tr("lists"));
        else if (o == "meta") parts.push_back(tr("descriptions"));
        else if (o == "stream") parts.push_back(tr(addon.torrents ? "torrents" : "streams"));
        else if (o == "subtitles") parts.push_back(tr("subtitles"));
    }
    return joined(parts, comma());
}

// Only the server: the rest may contain keys, and people send photos of the screen.
std::string server_name(const std::string& url) {
    const size_t from = url.find("://");
    if (from == std::string::npos) return "";
    return url.substr(from + 3, url.find('/', from + 3) - from - 3);
}

// First entry of a list of `count` that keeps `at` in view.
int first_shown(int at, int count, int room) { return std::clamp(at - room / 2, 0, std::max(0, count - room)); }

}  // namespace

const stremio::Item* Shell::Rows::focused() const {
    if (visible.empty()) return nullptr;
    const size_t at = visible[static_cast<size_t>(row)];
    const auto& items = content->rows[at].items;
    return items.empty() ? nullptr : &items[static_cast<size_t>(column[at])];
}

bool Shell::shows_episodes() const { return title_ready() && !details_->videos.empty() && episode_.empty(); }

bool Shell::title_ready() const { return details_ && details_->id == title_.id && details_->type == title_.type; }

std::vector<const stremio::Video*> Shell::episodes() const {
    std::vector<const stremio::Video*> list;
    if (seasons_.empty()) return list;
    for (const auto& v : details_->videos)
        if (v.season == seasons_[season_]) list.push_back(&v);
    return list;
}

Shell::Action Shell::take_action() {
    Action action;
    std::swap(action, action_);
    return action;
}

void Shell::show_message(const std::string& text) {
    message_ = tr(text);
    dirty_ = true;
}

void Shell::search(const std::string& query) {
    if (query.empty()) return;
    settings_.now.keep_search(query);
    write_settings();
    searches_ = false;
    query_ = query;
    searching_ = true;
    found_ = {};
    leave_screen();
    screen_ = Screen::Search;
    dirty_ = true;
    library_.search(query);
}

// --- Buttons

void Shell::press(Button button, bool still_down) {
    still_down_ = still_down;
    // What comes next is on the left then.
    if (arabic()) {
        const bool sideways = shows_rows() || screen_ == Screen::Title || (screen_ == Screen::Settings && choosing_ < 0);
        if (button == Button::Left || button == Button::Right) button = button == Button::Left ? Button::Right : Button::Left;
        else if (sideways && (button == Button::L1 || button == Button::R1)) button = button == Button::L1 ? Button::R1 : Button::L1;
    }
    dirty_ = true;
    message_.clear();
    wanted_ = Wanted::No;
    in_a_row_ = 0;
    const bool held = now_us_ - pressed_at_us_ < kHeldUs;
    pressed_at_us_ = now_us_;
    if (going_on_) {
        going_on_ = false;
        if (button == Button::Circle) return show_message("Stopped. Cross plays the next episode.");
    }
    sure_before_ = std::move(sure_);
    sure_.clear();
    frame_starts_ = true;
    moved_on_ = screen_;
    if (menu_) return press_menu(button);
    if (searches_) return press_searches(button);
    // The menu is next to the first title.
    const bool choosing = shows_grid() && grid().choosing;
    const bool at_the_side = shows_grid() ? !choosing && (grid().on_filters ? grid().filter == 0 : grid().at % kGridColumns == 0)
                                          : shows_rows() && (home_.visible.empty() || home_.focused_column() == 0);
    if (button == Button::Options || (button == Button::Left && !held && at_the_side)) {
        return open_menu();
    }
    if (button == Button::Triangle && (shows_rows() || (shows_grid() && !choosing))) {
        return open_search();
    }
    switch (screen_) {
        case Screen::Home: return press_rows(home_, button);
        case Screen::Discover:
        case Screen::Search:
        case Screen::History:
        case Screen::Library: return press_grid(button);
        case Screen::Title: return press_title(button);
        case Screen::Addons: return press_addons(button);
        case Screen::Account: return press_account(button);
        case Screen::Settings: return press_settings(button);
        case Screen::Films: return press_films(button);
        case Screen::Addon:
            if (button == Button::Circle) {
                screen_ = Screen::Addons;
                library_.close_addon();
            }
            if (button == Button::Cross && addon_ && addon_->found && !addon_->installed && !addon_->needs_configuration && !installing_) {
                if (addons_->locked) return show_message(kLocked);
                installing_ = true;
                library_.install_addon();
            }
            return;
    }
}

void Shell::open_menu() {
    menu_ = true;
    menu_at_ = std::max(0, menu_here());
    menu_away_ = settings_.now.motion ? kMenuWide : 0;
}

void Shell::open_search() {
    search_at_ = 0;
    searches_ = !settings_.now.searches.empty();
    if (!searches_) action_.kind = Action::Kind::AskSearch;
}

void Shell::press_searches(Button button) {
    auto& all = settings_.now.searches;
    const int count = static_cast<int>(all.size());
    search_at_ = std::clamp(search_at_, 0, count);
    if (button == Button::Up) search_at_ = std::max(0, search_at_ - 1);
    if (button == Button::Down) search_at_ = std::min(count, search_at_ + 1);
    if (button == Button::Circle || button == Button::Options) searches_ = false;
    if (button == Button::Square && search_at_ > 0) {
        all.erase(all.begin() + search_at_ - 1);
        search_at_ = std::min(search_at_, count - 1);
        searches_ = !all.empty();
        write_settings();
    }
    if (button == Button::Triangle || (button == Button::Cross && search_at_ == 0)) {
        searches_ = false;
        action_.kind = Action::Kind::AskSearch;
    } else if (button == Button::Cross) {
        search(std::string(all[static_cast<size_t>(search_at_ - 1)]));
    }
}

void Shell::draw_searches(Canvas& c) {
    constexpr int kWidth = 760, kTop = 150, kEach = 62;
    const auto& all = settings_.now.searches;
    const int x = (c.width() - kWidth) / 2, count = static_cast<int>(all.size()) + 1;
    c.shade(0, 0, c.width(), c.height(), 0, 170);
    c.round(x, kTop, kWidth, 90 + count * kEach + 16, kRound + 6, kCard);
    c.text(font_, x + 32, kTop + 56, 34, kText, tr("Search"));
    for (int i = 0; i < count; ++i) {
        const int y = kTop + 90 + i * kEach;
        const bool here = i == search_at_;
        if (here) c.round(x + 10, y, kWidth - 20, kEach - 4, kRound, kAccent);
        draw_icon(c, i == 0 ? Icon::Search : Icon::History, x + 26, y + (kEach - 4 - kIconSize) / 2, here ? kText : kMuted);
        c.text(font_, x + 84, y + 39, 28, here ? kText : kMuted, i == 0 ? tr("Something new") : one_line(font_, all[static_cast<size_t>(i - 1)]), x + kWidth - 32);
    }
    std::vector<std::pair<std::string, std::string>> hints{{"Cross", search_at_ == 0 ? "Write" : "Search"}};
    if (search_at_ > 0) hints.push_back({"Square", "Remove"});
    hints.push_back({"Circle", "Back"});
    draw_hints(c, hints, kRowsLeft);
}

void Shell::press_menu(Button button) {
    if (button == Button::Circle || button == Button::Options || button == Button::Right) menu_ = false;
    if (button == Button::Up) menu_at_ = (menu_at_ + kMenuCount - 1) % kMenuCount;
    if (button == Button::Down) menu_at_ = (menu_at_ + 1) % kMenuCount;
    if (button != Button::Cross) return;
    menu_ = false;
    if (menu_at_ == kClose && !sure("exit", "Cross again closes the application.")) {
        menu_ = true;
        return;
    }
    if (menu_at_ == kToSearch) {
        return open_search();  // the screen stays until something is typed
    }
    if (menu_at_ <= kLoadAgain) leave_screen();
    switch (menu_at_) {
        case kToHome: screen_ = Screen::Home; break;
        case kToDiscover: open_discover(); break;
        case kToLibrary: screen_ = Screen::Library; break;
        case kToHistory: screen_ = Screen::History; break;
        case kToAddons: screen_ = Screen::Addons; break;
        case kToAccount: screen_ = Screen::Account; break;
        case kToSettings: open_settings(); break;
        case kToFilms:
            screen_ = Screen::Films;
            if (films_) films_->refresh();
            film_at_ = 0;
            break;
        case kLoadAgain:
            screen_ = Screen::Home;
            home_ = {};
            asked_from_ = asked_to_ = -1;
            again_at_us_ = 0;
            library_.retry(true);
            break;
        case kTestScreens: action_.kind = Action::Kind::Tests; break;
        case kClose: action_.kind = Action::Kind::Exit; break;
        default: break;
    }
}

int Shell::menu_here() const {
    switch (screen_) {
        case Screen::Home: return kToHome;
        case Screen::Discover: return kToDiscover;
        case Screen::Search: return kToSearch;
        case Screen::Library: return kToLibrary;
        case Screen::History: return kToHistory;
        case Screen::Addons:
        case Screen::Addon: return kToAddons;
        case Screen::Account: return kToAccount;
        case Screen::Settings: return kToSettings;
        case Screen::Films: return kToFilms;
        case Screen::Title: break;
    }
    return -1;
}

bool Shell::sure(const std::string& what, const std::string& message) {
    if (sure_before_ == what) return true;
    sure_ = what;
    show_message(message);
    return false;
}

void Shell::leave_screen() {
    if (screen_ == Screen::Title) close_title();
    if (screen_ == Screen::Account) library_.cancel_sign_in();
    if (screen_ == Screen::Addon) library_.close_addon();
}

// "By address", "From the file", the add-ons, and maybe "Put back".
int Shell::addon_lines() const {
    return addons_ ? 2 + static_cast<int>(addons_->installed.size()) + addons_->standard_missing : 2;
}

void Shell::check_addon(const std::string& address) {
    if (address.find_first_not_of(" \r\n\t") == std::string::npos) return;
    addon_.reset();
    message_.clear();
    installing_ = false;
    screen_ = Screen::Addon;
    dirty_ = true;
    library_.close_addon();  // the same address may have failed before
    library_.check_addon(address);
}

void Shell::press_addons(Button button) {
    const int count = addon_lines(), at = addon_at_ - 2;
    if (button == Button::Circle) screen_ = Screen::Home;
    if (button == Button::Up) addon_at_ = std::max(0, addon_at_ - 1);
    if (button == Button::Down) addon_at_ = std::min(count - 1, addon_at_ + 1);
    if (button == Button::Triangle || (button == Button::Cross && addon_at_ == 0)) action_.kind = Action::Kind::AskAddress;
    if (button == Button::Cross && addon_at_ == 1) action_.kind = Action::Kind::ReadAddress;
    if (at < 0 || !addons_) return;
    if (addons_->locked && (button == Button::Square || button == Button::Cross)) return show_message(kLocked);
    if (at >= static_cast<int>(addons_->installed.size())) {
        if (button == Button::Cross) library_.restore_addons();
        return;
    }
    if (button != Button::Square) return;
    const stremio::Addon& addon = addons_->installed[static_cast<size_t>(at)];
    if (addon.is_protected) return show_message(addon.name + " is needed for the lists and cannot be removed.");
    const char* const where = account_ && !account_->user.empty() ? " from your account, on all devices." : ".";
    if (sure("addon " + addon.url, "Square again removes " + addon.name + where)) library_.remove_addon(addon.url);
}

void Shell::press_account(Button button) {
    if (button == Button::Circle) {
        leave_screen();
        screen_ = Screen::Home;
    }
    if (!account_ || account_->signing_in) return;
    if (account_->user.empty()) {
        if (button == Button::Cross && !(account_->asking && account_->code.empty())) library_.sign_in();
        return;
    }
    if (button == Button::Cross && !account_->syncing) library_.sync();
    if (button == Button::Square && sure("sign out", "Square again signs out. What this console had before comes back."))
        library_.sign_out();
}

// Asks whether the code was confirmed, for as long as it is on the screen.
void Shell::follow_sign_in(uint64_t now) {
    if (screen_ != Screen::Account || !account_ || account_->code.empty()) return;
    if (account_->code != code_) {
        code_ = account_->code;
        code_since_us_ = checked_at_us_ = now;
    }
    if (now - code_since_us_ > kCodeLivesUs) {
        code_.clear();
        library_.cancel_sign_in();
        return show_message("The code is too old now. Cross asks for a new one.");
    }
    if (now - checked_at_us_ < kCheckCodeUs) return;
    checked_at_us_ = now;
    library_.check_sign_in();
}

void Shell::press_films(Button button) {
    if (!films_) {
        if (button == Button::Circle) screen_ = Screen::Home;
        return;
    }
    const auto& lines = films_->lines();
    const int count = static_cast<int>(lines.size());
    if (button == Button::Circle) {
        if (!films_->leave()) screen_ = Screen::Home;
        film_at_ = films_->focus();
        return;
    }
    if (button == Button::Triangle) {
        films_->refresh();
        film_at_ = std::clamp(film_at_, 0, std::max(0, static_cast<int>(films_->lines().size()) - 1));
        return;
    }
    if (button == Button::Up) film_at_ = std::max(0, film_at_ - 1);
    if (button == Button::Down) film_at_ = std::min(std::max(0, count - 1), film_at_ + 1);
    if (button == Button::L1) film_at_ = std::max(0, film_at_ - kFilmRows);
    if (button == Button::R1) film_at_ = std::min(std::max(0, count - 1), film_at_ + kFilmRows);
    if (film_at_ >= count || (button != Button::Cross && button != Button::Square)) return;
    const Films::Line line = lines[static_cast<size_t>(film_at_)];
    if (line.search) {
        if (button == Button::Cross) action_.kind = Action::Kind::AskFilm;
        return;
    }
    if (line.folder) {
        if (button == Button::Square) return;
        films_->enter(line);
        film_at_ = 0;
        if (!films_->trouble().empty()) show_message(films_->trouble());
        return;
    }
    action_.kind = Action::Kind::Play;
    stage_.release();  // memory for the film
    action_.stream = films_->stream(line);
    action_.title = line.name;
    action_.start_ms = button == Button::Square ? 0 : line.left_ms;
}

void Shell::search_films(const std::string& query) {
    if (!films_) return;
    films_->search(query);
    film_at_ = 0;
    dirty_ = true;
}

void Shell::set_server(const std::string& address) {
    const size_t from = address.find_first_not_of(" \r\n\t");
    settings_.now.server = from == std::string::npos ? "" : address.substr(from, address.find_last_not_of(" \r\n\t") + 1 - from);
    library_.set_server(settings_.now.server);
    dirty_ = true;
    if (!settings_.save()) show_message("This cannot be written: it is only for now.");
}

void Shell::set_translation_key(const std::string& key) {
    if (!settings_.keep_translation_key(key)) show_message("This cannot be written: it is only for now.");
    dirty_ = true;
}

void Shell::load_rows_again() {
    asked_from_ = asked_to_ = -1;
    again_at_us_ = 0;
    library_.retry(false);
}

void Shell::follow_failures(uint64_t now) {
    now_us_ = now;
    if (!home_.content) return;
    const auto& all = home_.content->rows;
    const auto lost = [&](size_t i) { return all[i].progress == Progress::Failed && all[i].error.find("HTTP ") == std::string::npos; };
    if (std::none_of(home_.visible.begin(), home_.visible.end(), lost)) {
        again_at_us_ = 0;
        const bool waiting = std::any_of(home_.visible.begin(), home_.visible.end(), [&](size_t i) { return all[i].progress != Progress::Ready; });
        if (!waiting) again_tries_ = 0;
        return;
    }
    if (again_at_us_ == 0) again_at_us_ = now + (kFirstAgainUs << std::min(again_tries_, 3));
    // Not while the user looks around, nor for a screen that is not there.
    if (screen_ != Screen::Home || menu_ || now < again_at_us_ || now - pressed_at_us_ < 3 * kSecondUs) return;
    ++again_tries_;
    load_rows_again();
}

bool Shell::title_failed() const {
    if (!title_ready() || details_->meta_loading || details_->streams_loading) return false;
    return !details_->meta_error.empty() || !details_->streams_failed.empty();
}

void Shell::load_title_again() {
    languages_for_.clear();
    const std::string video = details_->video;
    details_.reset();
    library_.close_details();  // or stremio-core would keep the answers it has
    library_.ask_all();
    library_.open_details(title_.type, title_.id, title_.type == "movie" ? "" : video);
}

void Shell::forget(const stremio::Item& item) {
    const std::string id = item.id;  // the list may be replaced
    if (screen_ == Screen::Library) {
        if (!sure("forget " + id, "Square again takes " + item.name + " out of the library.")) return;
    } else if (item.saved && !sure("forget " + id, "It is in your library: Square again removes it from both.")) {
        return;  // stremio-core keeps both in one place
    }
    if (taste_) taste_->forget(id);
    library_.forget(id);
}

void Shell::press_rows(Rows& rows, Button button) {
    if (rows.visible.empty()) return;
    rows.touched = true;
    const int count = static_cast<int>(rows.visible.size());
    const size_t at = rows.visible[static_cast<size_t>(rows.row)];
    const int items = static_cast<int>(rows.content->rows[at].items.size());
    const int page = (kScreenW - kRowsLeft - kMargin) / each_wide(rows.content->rows[at]);
    int& column = rows.focused_column();
    if (button == Button::Cross && screen_ == Screen::Home && rows.content->rows[at].progress == Progress::Failed) return load_rows_again();
    const auto go = [&](int to) { column = std::clamp(to, 0, std::max(0, items - 1)); };
    switch (button) {
        case Button::Up: rows.row = std::max(0, rows.row - 1); break;
        case Button::Down: rows.row = std::min(count - 1, rows.row + 1); break;
        case Button::Left: go(column - 1); break;
        case Button::Right: go(column + 1); break;
        case Button::L1: go(column - page); break;
        case Button::R1: go(column + page); break;
        case Button::Circle:
            // To the start of the row, to the first row, to the menu.
            if (column > 0) column = 0;
            else if (rows.row > 0) rows.row = 0;
            else open_menu();
            break;
        case Button::Cross:
            if (const auto* item = rows.focused()) focus_genre() ? open_genre(*item) : open_title(*item);
            break;
        case Button::Square:
            if (const auto* item = rows.focused()) {
                if (focus_unfinished()) library_.stop_watching(item->id);
                else if (!focus_genre()) keep(*item);
            }
            break;
        default: break;
    }
}

void Shell::open_title(const stremio::Item& item) {
    const bool unfinished = focus_unfinished();
    came_from_ = screen_;
    before_.clear();
    // An unfinished series goes on with its episode.
    show_title(stremio::Item(item), unfinished ? item.video : "");
}

void Shell::show_title(const stremio::Item& item, const std::string& video) {
    title_ = stremio::Item(item);  // the row may be replaced
    screen_ = Screen::Title;
    details_.reset();
    episode_ = std::string(video);
    seasons_.clear();
    season_ = 0;
    episode_at_ = stream_at_ = 0;
    episode_found_ = false;
    stream_chosen_ = false;
    similar_.clear();
    to_front();
    tried_.clear();
    library_.open_details(title_.type, title_.id, episode_);
}

void Shell::to_front() {
    sources_open_ = on_similar_ = false;
    choice_at_ = similar_at_ = 0;
    similar_shift_ = 0;
}

bool Shell::focus_genre() const {
    return screen_ == Screen::Home && home_.focused() && home_.content->rows[home_.visible[static_cast<size_t>(home_.row)]].type == stremio::kGenres;
}

void Shell::keep(const stremio::Item& item) {
    const std::string id = item.id;
    if (kept_.count(id) == 0) {
        keeping_ = id;  // once it is there, that is said
        library_.keep(id, true);
    } else if (sure("unsave " + id, "Square again takes it out of the library, and out of the history.")) {
        library_.keep(id, false);
    }
}

void Shell::open_genre(const stremio::Item& genre) {
    const stremio::Wish wish = discover_.titles.want(genre.type, genre.name);
    new_titles(discover_);
    discover_.on_filters = discover_.choosing = false;
    discover_.filter = 0;
    discover_wanted_ = true;
    screen_ = Screen::Discover;
    library_.discover(wish);
}

stremio::Row Shell::genres() {
    // A title of every kind, for its picture. Each only once, and films first.
    for (const bool films : {true, false})
        for (const auto& row : made_board_->rows) {
            if (row.type == stremio::kContinue) continue;
            for (const auto& item : row.items) {
                if ((item.type == "movie") != films || item.poster.empty()) continue;
                if (!films && item.type != "series") continue;
                if (std::any_of(genres_.begin(), genres_.end(), [&](const auto& g) { return g.poster == item.poster; })) continue;
                for (const auto& genre : item.genres) {
                    if (std::find(std::begin(kKinds), std::end(kKinds), genre) == std::end(kKinds)) continue;
                    if (std::any_of(genres_.begin(), genres_.end(), [&](const auto& g) { return g.name == genre; })) continue;
                    stremio::Item one;
                    one.id = "genre " + genre, one.type = item.type, one.name = genre, one.poster = item.poster, one.background = stremio::wide_picture(item);
                    genres_.push_back(std::move(one));
                    break;
                }
            }
        }
    stremio::Row row;
    row.index = -1;
    row.title = "Kinds of films";
    row.type = stremio::kGenres;
    row.progress = Progress::Ready;
    if (genres_.size() >= kFewestGenres)
        for (const char* const kind : kKinds)
            for (const auto& one : genres_)
                if (one.name == kind) row.items.push_back(one);
    return row;
}

bool Shell::focus_unfinished() const {
    return screen_ == Screen::Home && home_.focused() &&
           home_.content->rows[home_.visible[static_cast<size_t>(home_.row)]].type == stremio::kContinue;
}

uint64_t Shell::resume_ms() const {
    const bool current = title_ready() && (episode_.empty() || details_->video == episode_);
    return current && !shows_episodes() ? details_->resume_ms : 0;
}

// A series opens at the episode after the last one that was seen.
void Shell::find_next_episode() {
    const auto& all = details_->videos;
    size_t next = 0;
    for (size_t i = 0; i < all.size(); ++i)
        if (all[i].watched && all[i].season != 0) next = i + 1;
    if (next == 0 || next >= all.size() || all[next].season == 0) return;
    season_ = static_cast<size_t>(std::find(seasons_.begin(), seasons_.end(), all[next].season) - seasons_.begin());
    episode_at_ = 0;
    for (size_t i = 0; i < next; ++i) episode_at_ += all[i].season == all[next].season;
}

void Shell::name_episode() {
    for (const auto& v : details_->videos) {
        if (v.id != episode_) continue;
        episode_name_ = v.episode > 0 ? std::to_string(v.season) + "x" + std::to_string(v.episode) + "  " + v.title : v.title;
        season_ = static_cast<size_t>(std::find(seasons_.begin(), seasons_.end(), v.season) - seasons_.begin());
        const auto list = episodes();
        episode_at_ = static_cast<int>(std::find(list.begin(), list.end(), &v) - list.begin());
        return;
    }
}

void Shell::play(bool from_start) {
    const int count = static_cast<int>(details_->streams.size());
    if (stream_at_ >= count || (!episode_.empty() && details_->video != episode_)) return;
    const stremio::Stream& stream = details_->streams[static_cast<size_t>(stream_at_)];
    if (stream.url.empty()) return show_message("Cannot be played here: " + stream.reason);
    action_.kind = Action::Kind::Play;
    stage_.release();  // memory for the film
    action_.stream = played_ = stream;
    action_.start_ms = from_start ? 0 : resume_ms();
    from_start_ = from_start;
    ahead_after_.clear();
    ours_ = stream_at_ == suggested_;
    changes_ = 0;
    action_.again = false;
    action_.by_itself = ours_ && settings_.now.change_source;
    auto left = tried_;
    left.push_back(stream.url);
    action_.others = suggestion(*details_, left) >= 0;
    action_.title = details_->name.empty() ? title_.name : details_->name;
    action_.about = {details_->name.empty() ? title_.name : details_->name, episode_.empty() ? "" : episode_name_, title_facts(), details_->description,
                     images_.get(!details_->poster.empty() ? details_->poster : title_.poster, kPosterW, kPosterH), backdrop(), stremio::stated_minutes(details_->runtime)};
    action_.about.id = title_.id;
    action_.about.language = made_in(details_->countries);
    action_.about.logo = images_.logo(!details_->logo.empty() ? details_->logo : stremio::logo_picture(title_), kLogoW, kLogoH, false);
    if (action_.about.logo && action_.about.logo->width == 0) action_.about.logo.reset();
    if (!action_.about.poster) action_.about.poster = images_.get(title_.poster, kPosterW, kPosterH);
    if (!episode_.empty()) action_.title += "  \u00b7  " + episode_name_;
}

int Shell::suggestion(const stremio::Details& of, const std::vector<std::string>& before) const {
    // Nor what was given up here since the application began.
    auto tried = before;
    for (const auto& [url, outcome] : tested_)
        if (outcome.gave_up || outcome.wrong) tried.push_back(url);
    return stremio::suggested(of.streams, stremio::stated_minutes(of.runtime), settings_.now.line_kb * 1000.0, tried, experience_ ? experience_->lessons() : stremio::Lessons{}, settings_.now.quality);
}

void Shell::played(const Outcome& outcome) {
    if (experience_) experience_->add(played_, outcome);
    if (taste_ && outcome.started && !outcome.wrong && !played_.local && title_ready()) {
        taste_->played(*details_);
        taste_changed_ = true;
        version_seen_ = library_.version() - 1;  // takes the lists again
    }
    if ((outcome.started || outcome.gave_up || outcome.wrong) && !played_.local) tested_[played_.url] = outcome;
}

void Shell::play_another(int64_t at_ms, bool by_itself) {
    if (screen_ != Screen::Title || !title_ready() || shows_episodes()) return;
    tried_.push_back(played_.url);
    const int next = suggestion(*details_, tried_);
    if (next < 0) return show_message("There is no other source to suggest.");
    stream_at_ = suggested_ = next;
    stream_chosen_ = true;
    const int changes = changes_ + by_itself;
    const bool ours = ours_;
    play(from_start_);
    if (action_.kind != Action::Kind::Play) return;
    changes_ = changes, ours_ = ours;
    if (at_ms >= 0) action_.start_ms = static_cast<uint64_t>(at_ms);
    action_.again = true;
    // Not from one to the next for ever: then it is the line, or the film.
    action_.by_itself = ours && settings_.now.change_source && changes_ < kMostChanges;
    dirty_ = true;
}

void Shell::film_at(const std::string& path, uint64_t ms, uint64_t length_ms, bool now) {
    if (films_) films_->at(path, ms, length_ms, now);
    dirty_ = true;
}

void Shell::find_similar() {
    if (on_similar_ || !title_ready() || details_->genres.empty() || (similar_to_ == details_->id && similar_from_ == home_.content && !similar_.empty())) return;
    similar_to_ = details_->id;
    similar_from_ = home_.content;
    similar_ = home_.content ? stremio::similar_titles(*details_, *home_.content, kMostSimilar) : std::vector<stremio::Item>();
}

const stremio::Video* Shell::after_this() const {
    if (!title_ready() || episode_.empty()) return nullptr;
    const auto& all = details_->videos;
    const auto at = std::find_if(all.begin(), all.end(), [this](const auto& v) { return v.id == episode_; });
    // The specials come last; nothing leads from the last season to them.
    if (at == all.end() || at + 1 == all.end() || ((at + 1)->season == 0 && at->season != 0)) return nullptr;
    return &*(at + 1);
}

// Near its end the sources of the next episode are asked for: then it begins without waiting.
void Shell::playing_at(uint64_t ms, uint64_t length_ms) {
    if (screen_ != Screen::Title || ahead_after_ == episode_ || length_ms == 0 || ms > length_ms || length_ms - ms > kAheadMs || ms < length_ms / 2) return;
    ahead_after_ = episode_;
    if (const auto* next = after_this()) library_.ahead(title_.type, title_.id, next->id);
}

void Shell::look_for_subtitles() {
    const std::string video = screen_ != Screen::Title || settings_.now.subtitles.empty() ? "" : !episode_.empty() ? episode_ : title_.type == "movie" ? title_.id : "";
    if (video == languages_for_) return;
    languages_for_ = video;
    if (!video.empty()) library_.look_for_languages(title_.type, video);
}

std::string Shell::about_subtitles(bool& good) const {
    const std::string& wanted = settings_.now.subtitles;
    const auto has = library_.languages();
    if (languages_for_.empty() || has->video != languages_for_) return "";
    int there = 0;
    bool english = false;
    for (const auto& [code, count] : has->found) {
        const std::string name = language_name(code);
        if (name == wanted) there += count;
        english |= name == "English";
    }
    // Some come with the source.
    const int next = !stream_chosen_ && suggested_ >= 0 ? suggested_ : stream_at_;
    if (title_ready() && next < static_cast<int>(details_->streams.size()))
        for (const auto& s : details_->streams[static_cast<size_t>(next)].subtitles) there += language_name(s.language) == wanted;
    good = there > 0;
    if (good) return "Subtitles in " + wanted + ": " + std::to_string(there);
    if (has->loading) return "Looking for subtitles...";
    if (has->failed) return "Not known whether there are subtitles: an add-on did not answer";
    if (english && wanted == "Arabic" && settings_.now.translate)
        return settings_.translation_key().empty() ? "No Arabic subtitles. Short episodes are translated from English by machine, films need a key: see Settings"
                                                    : "No Arabic subtitles. A machine translates the English ones";
    return english && wanted != "English" ? "No subtitles in " + wanted + ". There are English ones" : "No subtitles in " + wanted + " were found";
}

// Whoever stops at an unfinished title will probably go on with it.
void Shell::look_ahead(uint64_t now) {
    const auto* item = !menu_ && focus_unfinished() ? home_.focused() : nullptr;
    const std::string key = item ? item->id + '\n' + item->video : "";
    if (key != ahead_) {
        ahead_ = key;
        ahead_since_us_ = now;
    }
    if (key.empty() || now - ahead_since_us_ < kAheadRestUs) return;
    const auto asked = asked_ahead_.find(key);
    if (asked != asked_ahead_.end() && now - asked->second < kAheadAgainUs) return;
    if (asked_ahead_.size() > 200) asked_ahead_.clear();
    asked_ahead_[key] = now;
    library_.ahead(item->type, item->id, item->video);
}

void Shell::finished() {
    if (screen_ == Screen::Films) {
        if (!films_ || film_at_ >= static_cast<int>(films_->lines().size())) return;
        // From another list to the folder: there is what comes next.
        const std::string film = films_->lines()[static_cast<size_t>(film_at_)].path;
        const bool there = films_->show(film);
        film_at_ = films_->focus();
        const int next = film_at_ + 1;
        if (!there || next >= static_cast<int>(films_->lines().size())) return;
        film_at_ = next;
        return show_message("The next film of this folder. Cross plays it.");
    }
    if (screen_ != Screen::Title || !title_ready() || episode_.empty()) return;
    const stremio::Video* const next = after_this();
    if (!next) return;
    episode_ = std::string(next->id);
    name_episode();
    to_front();
    stream_at_ = 0;
    stream_chosen_ = false;
    tried_.clear();
    library_.open_details(title_.type, title_.id, episode_);
    going_on_ = settings_.now.next_episode && in_a_row_ < kMostInARow;
    next_at_us_ = seconds_told_ = 0;
    show_message(going_on_ ? "Looking for the next episode..." : in_a_row_ > 0 ? "Still watching? Cross plays the next episode."
                                                                               : "The next episode. Cross plays it.");
}

// Only the same release: another one may be in another language.
int Shell::like_the_last() const {
    const auto& all = details_->streams;
    for (const bool by_group : {true, false})
        for (size_t i = 0; i < all.size(); ++i) {
            const auto& s = all[i];
            if (s.url.empty() || s.addon != played_.addon) continue;
            if (by_group ? !s.group.empty() && s.group == played_.group : s.name == played_.name) return static_cast<int>(i);
        }
    return -1;
}

void Shell::follow_episode(uint64_t now) {
    if (!going_on_ || !title_ready() || details_->video != episode_) return;
    const int found = like_the_last();
    if (found < 0) {
        next_at_us_ = 0;
        if (details_->streams_loading || details_->meta_loading) return;
        going_on_ = false;
        return show_message("The next episode does not have the same stream. Choose one.");
    }
    if (next_at_us_ == 0) next_at_us_ = now + kNextEpisodeUs;
    stream_at_ = found;  // others may have come before it
    stream_chosen_ = true;
    if (now >= next_at_us_) {
        going_on_ = false;
        message_.clear();
        const int before = in_a_row_;
        play(false);
        in_a_row_ = before + 1;
        dirty_ = true;
        return;
    }
    const uint64_t seconds = (next_at_us_ - now + kSecondUs - 1) / kSecondUs;
    if (seconds == seconds_told_) return;
    seconds_told_ = seconds;
    show_message("The next episode in " + std::to_string(seconds) + ".   Cross: now.   Circle: stop.");
}

void Shell::close_title() {
    screen_ = came_from_;
    library_.close_details();
}

void Shell::keep_title() {
    if (details_->name.empty()) return;
    if (!details_->saved) {
        library_.save(true);
        show_message("It is in your library now.");
    } else if (sure("unsave", "Triangle again takes it out of the library, and out of the history.")) {
        library_.save(false);
    }
}

void Shell::press_title(Button button) {
    if (button == Button::Circle) {
        if (sources_open_) {
            sources_open_ = false;
        } else if (!episode_.empty() && (!title_ready() || !details_->videos.empty())) {
            episode_.clear();
            stream_at_ = 0;
        } else if (!before_.empty()) {
            const stremio::Item last = before_.back();
            before_.pop_back();
            library_.close_details();
            show_title(last, "");
        } else {
            close_title();
        }
        return;
    }
    if (!title_ready()) return;
    if (!shows_episodes() && title_failed() && (button == Button::R1 || button == Button::L1) && !on_similar_) {
        // Or a controller that lies on this button asks all add-ons again for hours.
        if (!still_down_) load_title_again();
        return;
    }
    if (button == Button::Triangle) return keep_title();
    if (shows_episodes()) {
        const auto list = episodes();
        const int count = static_cast<int>(list.size());
        const bool back = button == Button::Left || button == Button::L1;
        episode_found_ = true;
        if (button == Button::Square && count > 0) {
            const stremio::Video& v = *list[static_cast<size_t>(episode_at_)];
            library_.set_watched(v.id, !v.watched);
            return;
        }
        if (button == Button::Up) episode_at_ = std::max(0, episode_at_ - 1);
        if (button == Button::Down) episode_at_ = std::min(count - 1, episode_at_ + 1);
        if (back || button == Button::Right || button == Button::R1) {
            const size_t to = back ? (season_ > 0 ? season_ - 1 : 0) : std::min(season_ + 1, seasons_.size() - 1);
            if (to != season_) episode_at_ = 0;
            season_ = to;
        }
        if (button == Button::Cross && count > 0) {
            const stremio::Video& v = *list[static_cast<size_t>(episode_at_)];
            episode_ = v.id;
            name_episode();
            stream_at_ = 0;
            stream_chosen_ = false;
            to_front();
            tried_.clear();
            library_.open_details(title_.type, title_.id, v.id);
        }
        return;
    }
    if (sources_open_) press_streams(button);
    else press_front(button);
}

std::vector<Shell::Choice> Shell::choices() const {
    std::vector<Choice> all{Choice::Play};
    if (resume_ms() > 0) all.push_back(Choice::FromStart);
    all.push_back(Choice::Sources);
    all.push_back(Choice::Keep);
    return all;
}

void Shell::press_front(Button button) {
    const auto all = choices();
    choice_at_ = std::clamp(choice_at_, 0, static_cast<int>(all.size()) - 1);
    if (on_similar_) {
        const int last = static_cast<int>(similar_.size()) - 1, page = (kScreenW - 2 * kMargin) / (kPosterW + kGap);
        if (button == Button::Up) on_similar_ = false;
        const int step = button == Button::Left ? -1 : button == Button::Right ? 1 : button == Button::L1 ? -page : button == Button::R1 ? page : 0;
        similar_at_ = std::clamp(similar_at_ + step, 0, std::max(0, last));
        if (button == Button::Cross && last >= 0) {
            const stremio::Item to = similar_[static_cast<size_t>(similar_at_)];
            before_.push_back(title_);
            library_.close_details();
            show_title(to, "");
        }
        return;
    }
    if (button == Button::Left) choice_at_ = std::max(0, choice_at_ - 1);
    if (button == Button::Right) choice_at_ = std::min(static_cast<int>(all.size()) - 1, choice_at_ + 1);
    if (button == Button::Down && !similar_.empty()) on_similar_ = true;
    const bool from_start = button == Button::Square && resume_ms() > 0;
    if (button != Button::Cross && !from_start) return;
    const Choice what = from_start ? Choice::FromStart : all[static_cast<size_t>(choice_at_)];
    if (what == Choice::Keep) return keep_title();
    if (what == Choice::Sources) {
        sources_open_ = true;
        return;
    }
    if (details_->streams.empty() || (!episode_.empty() && details_->video != episode_)) {
        if (title_failed()) return load_title_again();
        const bool looking = details_->streams_loading || details_->meta_loading || !episode_.empty();
        if (!looking) return show_message("None of your add-ons has a stream for this title.");
        wanted_ = what == Choice::FromStart ? Wanted::FromStart : Wanted::Play;
        wanted_since_us_ = 0;
        return show_message("It plays as soon as a source is found.");
    }
    if (!stream_chosen_ && suggested_ >= 0) stream_at_ = suggested_;
    play(what == Choice::FromStart);
}

void Shell::follow_wanted(uint64_t now) {
    if (wanted_ == Wanted::No) return;
    if (screen_ != Screen::Title || !title_ready() || shows_episodes() || sources_open_) {
        wanted_ = Wanted::No;
        return;
    }
    if (!episode_.empty() && details_->video != episode_) return;  // the old list
    const bool looking = details_->streams_loading || details_->meta_loading;
    const int at = !stream_chosen_ && suggested_ >= 0 ? suggested_ : stream_at_;
    const bool there = at < static_cast<int>(details_->streams.size()) && !details_->streams[static_cast<size_t>(at)].url.empty();
    if (there && wanted_since_us_ == 0) wanted_since_us_ = now;
    if (looking && (!there || now - wanted_since_us_ < kBetterUs)) return;
    const bool from_start = std::exchange(wanted_, Wanted::No) == Wanted::FromStart;
    message_.clear();
    dirty_ = true;
    if (!there) return;  // the page says it
    stream_at_ = at;
    play(from_start);
}

void Shell::press_streams(Button button) {
    const int count = static_cast<int>(details_->streams.size());
    if (button == Button::Cross && count == 0 && title_failed()) return load_title_again();
    if (button == Button::Up) stream_at_ = std::max(0, stream_at_ - 1);
    if (button == Button::Down) stream_at_ = std::min(std::max(0, count - 1), stream_at_ + 1);
    if (button == Button::Up || button == Button::Down) stream_chosen_ = true;
    if (button == Button::Cross) play(false);
    if (button == Button::Square && resume_ms() > 0) play(true);
}

// --- Content

int Shell::Rows::above() const {
    int all = 0;
    for (int n = 0; n < row; ++n) all += high(content->rows[visible[static_cast<size_t>(n)]]);
    return all;
}

void Shell::take_rows(Rows& rows, std::shared_ptr<const stremio::Catalogs> content) {
    const size_t before = rows.visible.empty() ? 0 : rows.visible[static_cast<size_t>(rows.row)];
    const auto old = rows.content;
    const int above_before = rows.visible.empty() ? 0 : rows.above();
    rows.content = std::move(content);
    const auto& all = rows.content->rows;
    rows.column.resize(all.size(), 0);
    rows.shift.resize(all.size(), 0);
    rows.shift_target.resize(all.size(), 0);
    rows.visible.clear();
    rows.row = 0;
    for (size_t i = 0; i < all.size(); ++i) {
        if (all[i].progress == Progress::Ready && all[i].items.empty()) continue;  // nothing to show
        if (rows.touched && i <= before) rows.row = static_cast<int>(rows.visible.size());
        rows.visible.push_back(i);
        // What was just played is the first now: stay on the same title.
        if (old && i < old->rows.size() && rows.column[i] < static_cast<int>(old->rows[i].items.size())) {
            const auto& id = old->rows[i].items[static_cast<size_t>(rows.column[i])].id;
            const auto at = std::find_if(all[i].items.begin(), all[i].items.end(), [&](const auto& item) { return item.id == id; });
            if (rows.touched && at != all[i].items.end()) rows.column[i] = static_cast<int>(at - all[i].items.begin());
        }
        rows.column[i] = std::clamp(rows.column[i], 0, std::max(0, static_cast<int>(all[i].items.size()) - 1));
    }
    rows.row = std::clamp(rows.row, 0, std::max(0, static_cast<int>(rows.visible.size()) - 1));
    // A row that comes in above does not push what is on the screen.
    const int above = rows.visible.empty() ? 0 : rows.above();
    if (rows.touched) rows.scroll += above - above_before;
    rows.target = above;
}

void Shell::take_titles(Grid& g, std::shared_ptr<const stremio::Catalogs> content) {
    const auto& items = g.titles.items();
    const std::string id = g.at > 0 && g.at < static_cast<int>(items.size()) ? items[static_cast<size_t>(g.at)]->id : "";
    g.titles.take(std::move(content));
    const auto at = std::find_if(items.begin(), items.end(), [&](const auto* item) { return item->id == id; });
    if (!id.empty() && at != items.end()) g.at = static_cast<int>(at - items.begin());
}

void Shell::take_lists() {
    const auto board = library_.board(), history = library_.history(), library = library_.library();
    if (board == made_board_ && history == made_history_ && library == made_library_ && !taste_changed_) return;
    made_board_ = board, made_history_ = history, made_library_ = library;
    taste_changed_ = false;
    kept_.clear();
    seen_.clear();
    for (const auto& row : library->rows)
        for (const auto& item : row.items) kept_.insert(item.id);
    for (const auto* all : {library.get(), history.get()})
        for (const auto& row : all->rows)
            for (const auto& item : row.items)
                if (item.progress > 0) seen_[item.id] = item.progress;
    if (!keeping_.empty() && kept_.count(keeping_) != 0) {
        keeping_.clear();
        show_message("It is in your library now.");
    }
    if (!taste_) {
        take_rows(home_, board);
        take_titles(history_, history);
        return take_titles(saved_, library);
    }
    // The library keeps names and posters only. The rest is known from playing, or from a list.
    std::map<std::string, const stremio::Item*> listed;
    for (const auto& row : board->rows)
        if (row.type != stremio::kContinue)
            for (const auto& item : row.items) listed.emplace(item.id, &item);
    const auto describe = [&](stremio::Item& item) {
        taste_->describe(item);
        const auto at = listed.find(item.id);
        if (at == listed.end()) return;
        const stremio::Item& from = *at->second;
        for (const auto field : {&stremio::Item::year, &stremio::Item::runtime, &stremio::Item::rating, &stremio::Item::description, &stremio::Item::background, &stremio::Item::logo})
            if ((item.*field).empty()) item.*field = from.*field;
        if (item.genres.empty()) item.genres = from.genres;
    };
    const auto described = [&](const stremio::Catalogs& from) {
        auto to = std::make_shared<stremio::Catalogs>(from);
        for (auto& row : to->rows)
            for (auto& item : row.items) describe(item);
        return to;
    };
    const auto seen = described(*history), kept = described(*library);
    const auto home = described(*board);
    std::vector<stremio::Item> own;
    size_t place = 0;
    if (!home->rows.empty() && home->rows[0].type == stremio::kContinue) {
        own = home->rows[0].items;
        place = 1;
    }
    for (const auto* all : {seen.get(), kept.get()})
        for (const auto& row : all->rows) own.insert(own.end(), row.items.begin(), row.items.end());
    // Always there, so that the other rows keep their places; it is hidden when empty.
    if (!home->rows.empty()) {
        auto suggested = Taste::suggest(own, *board, kMostSuggested);
        stremio::Row row;
        row.index = -1;
        row.title = "For you";
        row.type = stremio::kForYou;
        row.progress = Progress::Ready;
        row.items = std::move(suggested.items);
        for (const auto& genre : suggested.genres) row.addon += (row.addon.empty() ? "" : "\n") + genre;
        home->rows.insert(home->rows.begin() + static_cast<std::ptrdiff_t>(place), std::move(row));
        // Under the first list.
        home->rows.insert(home->rows.begin() + static_cast<std::ptrdiff_t>(std::min(place + 2, home->rows.size())), genres());
    }
    take_rows(home_, home);
    take_titles(history_, seen);
    take_titles(saved_, kept);
}

void Shell::notice_new_rows() {
    std::string known;
    for (const auto& row : home_.content->rows)
        if (row.type != stremio::kContinue && row.type != stremio::kForYou && row.type != stremio::kGenres) known += std::to_string(row.index) + row.addon + '\n' + row.type + '\n' + row.title + '\n';
    if (known == rows_known_) return;
    rows_known_ = known;
    asked_from_ = asked_to_ = -1;
    // Discover has other lists to choose from.
    if (discover_.titles.there()) {
        discover_ = {};
        if (screen_ == Screen::Discover) open_discover();
    }
}

void Shell::take_content() {
    take_lists();
    notice_new_rows();
    addons_ = library_.addons();
    addon_at_ = std::clamp(addon_at_, 0, addon_lines() - 1);
    if (screen_ == Screen::Addon) {
        addon_ = library_.addon_page();
        if (installing_ && addon_->installed) {
            installing_ = false;
            screen_ = Screen::Addons;
            addon_at_ = 1 + static_cast<int>(addons_->installed.size());  // it is the last one
            show_message(addon_->addon.name + " is installed.");
            library_.close_addon();
        }
    }
    const bool was_in = account_ && !account_->user.empty();
    account_ = library_.account();
    if (account_->code.empty()) code_.clear();
    if (was_in && account_->user.empty()) {
        asked_from_ = asked_to_ = -1;  // other rows come
        if (taste_) taste_->clear();   // it was that of the account
        settings_.now.sounds.clear();
        settings_.now.searches.clear();
        genres_.clear();
        write_settings();
    }
    if (screen_ == Screen::Account && !was_in && !account_->user.empty() && version_known_) show_message("Signed in.");
    version_known_ = true;
    const auto found = library_.search_results();
    if (searching_ && found->query == query_) found_.titles.take(found);
    if (discover_wanted_) discover_.titles.take(library_.discovered());
    for (Grid* g : {&discover_, &found_, &history_, &saved_}) g->at = std::clamp(g->at, 0, std::max(0, static_cast<int>(g->titles.items().size()) - 1));
    if (screen_ != Screen::Title) return;
    const auto fresh = library_.details();
    if (fresh->id != title_.id || fresh->type != title_.type) return;
    const auto before = details_;
    const auto sorted = std::make_shared<stremio::Details>(*fresh);
    stremio::order_streams(sorted->streams, settings_.now.streams, settings_.now.quality);
    suggested_ = suggestion(*sorted, tried_);
    if (suggested_ > 0 && settings_.now.streams == stremio::StreamOrder::Best) {
        const auto first = sorted->streams.begin();
        std::rotate(first, first + suggested_, first + suggested_ + 1);
        suggested_ = 0;
    }
    details_ = sorted;
    seasons_.clear();
    for (const auto& v : details_->videos)
        if (std::find(seasons_.begin(), seasons_.end(), v.season) == seasons_.end()) seasons_.push_back(v.season);
    season_ = std::min(season_, seasons_.empty() ? 0 : seasons_.size() - 1);
    if (!episode_.empty() && !seasons_.empty()) name_episode();
    find_similar();
    if (episode_.empty() && !episode_found_) find_next_episode();
    for (size_t i = 0; !stream_chosen_ && i < details_->streams.size(); ++i)
        if (details_->streams[i].last) stream_at_ = static_cast<int>(i);
    // More have come: the chosen one may have another place now.
    if (stream_chosen_ && before && before->id == details_->id && before->video == details_->video && stream_at_ < static_cast<int>(before->streams.size())) {
        const auto& chosen = before->streams[static_cast<size_t>(stream_at_)];
        for (size_t i = 0; i < details_->streams.size(); ++i) {
            const auto& s = details_->streams[i];
            // A torrent gets its address once the streaming server has answered.
            if ((s.url != chosen.url && !s.url.empty() && !chosen.url.empty()) || s.name != chosen.name || s.addon != chosen.addon || s.description != chosen.description) continue;
            stream_at_ = static_cast<int>(i);
            break;
        }
    }
    stream_at_ = std::clamp(stream_at_, 0, std::max(0, static_cast<int>(details_->streams.size()) - 1));
    // Titles without a list of episodes have their streams under their own id.
    if (!details_->meta_loading && details_->meta_error.empty() && details_->videos.empty() &&
        details_->video.empty())
        library_.open_details(title_.type, title_.id, title_.id);
}

void Shell::open_discover() {
    screen_ = Screen::Discover;
    if (discover_.titles.there() && discover_.titles.progress() != Progress::Failed) return;
    discover_wanted_ = true;
    library_.discover(discover_.titles.wish());
}

void Shell::new_titles(Grid& g) {
    g.at = 0;
    g.scroll = 0;
    g.asked = 0;
    g.by_itself = 0;
}

void Shell::narrow(int option) {
    Grid& g = grid();
    const Filter filter = g.titles.filters()[static_cast<size_t>(g.filter)];
    g.choosing = false;
    if (option == filter.at) return;
    new_titles(g);
    if (g.titles.choose(filter, option)) library_.discover(g.titles.wish());
}

void Shell::press_grid(Button button) {
    Grid& g = grid();
    const auto& filters = g.titles.filters();
    const int count = static_cast<int>(g.titles.items().size()), kinds = static_cast<int>(filters.size());
    g.filter = std::clamp(g.filter, 0, std::max(0, kinds - 1));
    if (g.choosing && kinds > 0) {
        const int options = static_cast<int>(filters[static_cast<size_t>(g.filter)].values.size());
        const int step = button == Button::Up ? -1 : button == Button::Down ? 1 : button == Button::L1 ? -10 : button == Button::R1 ? 10 : 0;
        g.option = std::clamp(g.option + step, 0, std::max(0, options - 1));
        if (button == Button::Circle) g.choosing = false;
        if (button == Button::Cross) narrow(g.option);
        return;
    }
    g.choosing = false;
    if (button == Button::Circle) {
        // From far below first to the filters.
        if (g.on_filters || g.at < kGridColumns || kinds == 0) screen_ = Screen::Home;
        else g.on_filters = true, g.at = 0;
        return;
    }
    if (button == Button::Square && keeps() && !g.on_filters && count > 0) return forget(*g.titles.items()[static_cast<size_t>(g.at)]);
    if (button == Button::Square && !g.on_filters && count > 0) return keep(*g.titles.items()[static_cast<size_t>(g.at)]);
    if (button == Button::Square && g.titles.narrowed()) {
        new_titles(g);
        if (g.titles.clear()) library_.discover(g.titles.wish());
        return;
    }
    if (g.on_filters || count == 0) {
        g.on_filters = true;
        if (button == Button::Left) g.filter = std::max(0, g.filter - 1);
        if (button == Button::Right) g.filter = std::min(std::max(0, kinds - 1), g.filter + 1);
        if (button == Button::Down) {
            g.by_itself = 0;
            if (count > 0) g.on_filters = false;
        }
        if (button != Button::Cross) return;
        if (g.titles.progress() == Progress::Failed && count == 0) {
            if (screen_ == Screen::Search) return library_.search(query_);
            new_titles(g);
            return library_.discover(g.titles.wish());
        }
        if (kinds == 0) return;
        g.choosing = true;
        g.option = filters[static_cast<size_t>(g.filter)].at;
        return;
    }
    const int row = g.at / kGridColumns, last_row = (count - 1) / kGridColumns;
    if (button != Button::Cross) g.by_itself = 0;
    switch (button) {
        case Button::Left: g.at -= g.at % kGridColumns > 0; break;
        case Button::Right: g.at += g.at % kGridColumns < kGridColumns - 1 && g.at + 1 < count; break;
        case Button::Up:
            if (row == 0) g.on_filters = kinds > 0;
            else g.at -= kGridColumns;
            break;
        case Button::Down:
            if (row < last_row) g.at = std::min(count - 1, g.at + kGridColumns);
            else if (g.titles.progress() == Progress::Failed && screen_ == Screen::Discover) library_.discover(g.titles.wish());  // a page that did not come
            break;
        case Button::L1: g.at = std::max(g.at % kGridColumns, g.at - 2 * kGridColumns); break;
        case Button::R1: g.at = std::min(count - 1, g.at + 2 * kGridColumns); break;
        case Button::Cross: open_title(*g.titles.items()[static_cast<size_t>(g.at)]); break;
        default: break;
    }
}

// The next page when the end comes near, and a few by themselves when few titles fit.
void Shell::ask_for_page() {
    if (screen_ != Screen::Discover) return;
    Grid& g = discover_;
    const auto& titles = g.titles;
    if (!titles.there() || !titles.more() || titles.progress() != Progress::Ready || titles.looked() == g.asked) return;
    const int rows_left = (static_cast<int>(titles.items().size()) - 1) / kGridColumns - g.at / kGridColumns;
    if (rows_left >= 2 || g.by_itself >= kPagesByItself) return;
    g.asked = titles.looked();
    ++g.by_itself;
    library_.discover_more();
}

// The rows in view and the one below, so that it is there when the user moves on.
void Shell::ask_for_rows() {
    if (screen_ != Screen::Home || home_.visible.empty()) return;
    const auto& all = home_.content->rows;
    const size_t last = std::min(home_.visible.size() - 1, static_cast<size_t>(home_.row) + 2);
    int from = -1, to = -1;
    for (size_t i = static_cast<size_t>(home_.row); i <= last; ++i) {
        const auto& row = all[home_.visible[i]];
        if (row.progress != Progress::Waiting) continue;
        if (from < 0) from = row.index;
        to = row.index;
    }
    if (from < 0 || (from >= asked_from_ && to <= asked_to_)) return;
    asked_from_ = from;
    asked_to_ = to;
    library_.load_board_rows(from, to);
}

bool Shell::move(double& value, double target, double step) {
    if (value == target) return false;
    value += (target - value) * step;
    if (std::fabs(target - value) < 0.5) value = target;
    return true;
}

bool Shell::update(uint64_t now) {
    if (const uint32_t version = library_.version(); version != version_seen_) {
        version_seen_ = version;
        take_content();
        dirty_ = true;
    }
    if (films_ && films_->update()) {
        film_at_ = 0;
        if (!films_->trouble().empty() && screen_ == Screen::Films) show_message(films_->trouble());
        dirty_ = true;
    }
    ask_for_rows();
    ask_for_page();
    follow_failures(now);
    follow_sign_in(now);
    follow_episode(now);
    follow_wanted(now);
    look_ahead(now);
    look_for_subtitles();
    if (std::exchange(setting_slides_, false)) save_at_us_ = now + kSlidesUs;
    if (save_at_us_ != 0 && now >= save_at_us_) write_settings();
    const double seconds = std::min(0.05, static_cast<double>(now - moved_at_us_) / 1e6);
    moved_at_us_ = now;
    const double step = settings_.now.motion ? 1 - std::exp(-14 * seconds) : 1;
    follow_motion(step);
    if (shows_rows()) {
        Rows& rows = home_;
        if (!rows.visible.empty()) {
            rows.target = rows.above();
            dirty_ |= move(rows.scroll, rows.target, step);
            const size_t at = rows.visible[static_cast<size_t>(rows.row)];
            const int each = each_wide(rows.content->rows[at]), room = (kScreenW - kRowsLeft - kMargin + kGap) / each;
            const int count = static_cast<int>(rows.content->rows[at].items.size());
            rows.shift_target[at] = first_shown(rows.column[at], count, room) * each;
            for (size_t i = 0; i < rows.shift.size(); ++i) dirty_ |= move(rows.shift[i], rows.shift_target[i], step);
        }
    }
    if (shows_rows()) {
        const auto* item = home_.focused();
        dirty_ |= stage_.update(item ? stremio::wide_picture(*item) : "", arabic(), now);
    } else if (shows_grid()) {
        // Two rows are in view.
        Grid& g = grid();
        const int rows = (static_cast<int>(g.titles.items().size()) + kGridColumns - 1) / kGridColumns;
        dirty_ |= move(g.scroll, std::clamp(g.at / kGridColumns - 1, 0, std::max(0, rows - 2)) * kGridRow, step);
    } else if (screen_ == Screen::Title) {
        dirty_ |= stage_.update(backdrop_url(), arabic(), now);
        const int room = (kScreenW - 2 * kMargin + kGap) / (kPosterW + kGap);
        dirty_ |= move(similar_shift_, first_shown(similar_at_, static_cast<int>(similar_.size()), room) * (kPosterW + kGap), step);
    }
    const bool draw = dirty_;
    dirty_ = false;
    return draw;
}

// --- Drawing

void Shell::draw(Canvas& c) {
    c.no_clip();
    fading_ = frame_drawn_ = false;
    if (arabic()) c.mirror(0, c.width());
    if (screen_ == Screen::Title) {
        draw_title(c);
    } else if (screen_ == Screen::Addons) {
        draw_addons(c);
    } else if (screen_ == Screen::Addon) {
        draw_addon(c);
    } else if (screen_ == Screen::Account) {
        draw_account(c);
    } else if (screen_ == Screen::Settings) {
        draw_settings(c);
    } else if (screen_ == Screen::Films) {
        draw_films(c);
    } else if (shows_grid()) {
        draw_grid(c);
    } else {
        stage_.draw(c, images_);
        c.text(font_, c.width() - kMargin - Canvas::measure(font_, 26, "Stremio"), 74, 26, kMuted, "Stremio");
        draw_hero(c);
        draw_rows(c, home_, kRowsTop);
        const bool failed = !home_.visible.empty() && home_.content->rows[home_.visible[static_cast<size_t>(home_.row)]].progress == Progress::Failed;
        std::vector<std::pair<std::string, std::string>> hints{{"Cross", failed ? "Try again" : "Open"}};
        if (focus_unfinished()) hints.push_back({"Square", "Remove"});
        else if (const auto* item = home_.focused(); item && !focus_genre()) hints.push_back({"Square", kept_.count(item->id) ? "Out of the library" : "Into the library"});
        hints.push_back({"Triangle", "Search"});
        hints.push_back({"Options", "Menu"});
        if (!home_.visible.empty() && (home_.row > 0 || home_.focused_column() > 0)) hints.push_back({"Circle", home_.focused_column() > 0 ? "To the start" : "To the top"});
        draw_hints(c, hints, kRowsLeft);
        draw_side(c);
    }
    if (searches_) draw_searches(c);
    if (menu_) draw_menu(c);
    frame_there_ = frame_drawn_;
    c.no_mirror();
}

void Shell::draw_hints(Canvas& c, const std::vector<std::pair<std::string, std::string>>& hints, int left) {
    const int y = c.height() - 34;
    if ((!shows_rows() && screen_ != Screen::Title) || menu_ || searches_) c.rect(0, c.height() - kFooter, c.width(), kFooter, kBackground);
    if (!message_.empty()) {
        c.text(font_, left, y, 28, kBusy, message_, c.width() - kMargin);
        return;
    }
    int x = left;
    for (const auto& [button, meaning] : hints) {
        x = c.text(font_, x, y, 26, kText, tr(button));
        x = c.text(font_, x + 12, y, 26, kMuted, tr(meaning)) + 48;
    }
}

// What the add-on says about it in its list: nothing more is asked for.
void Shell::draw_hero(Canvas& c) {
    const auto* item = home_.focused();
    if (!item) return;
    const int width = 1000;
    const bool genre = focus_genre();
    draw_name(c, genre ? tr(item->name) : item->name, genre ? "" : stremio::logo_picture(*item), kRowsLeft, 190, 560, 130, 58, 2);
    int y = 236;
    std::vector<std::string> facts{item->year, item->note.empty() ? "" : tr(item->note), item->runtime, item->rating.empty() ? "" : "IMDb " + item->rating};
    if (const int minutes = stremio::stated_minutes(item->runtime); arabic() && minutes > 0) facts[2] = tr(std::to_string(minutes) + " min");
    std::vector<std::string> genres;
    for (const auto& genre : item->genres) genres.push_back(tr(genre));
    facts.push_back(joined(genres, comma()));
    if (const std::string text = joined(facts, dot()); !text.empty()) {
        c.text(font_, kRowsLeft, y, 28, kBusy, line_start() + text, kRowsLeft + width);
        y += 46;
    }
    for (const auto& line : Canvas::wrap(font_, 26, one_line(font_, item->description), width, 4)) {
        c.text(font_, kRowsLeft, y, 26, kText, line);
        y += 36;
    }
}

void Shell::draw_rows(Canvas& c, Rows& rows, int top) {
    const int bottom = c.height() - kFooter;
    if (!rows.content || rows.visible.empty()) {
        c.text(font_, kRowsLeft, top + 60, 34, kMuted, tr("Loading..."));
        return;
    }
    c.clip(0, top, c.width(), bottom - top);
    int next = top - static_cast<int>(std::lround(rows.scroll - enter_));
    for (size_t n = 0; n < rows.visible.size(); ++n) {
        const size_t at = rows.visible[n];
        const int y = next;
        next += high(rows.content->rows[at]);
        if (next <= top || y >= bottom) continue;
        draw_row(c, rows.content->rows[at], y, rows.column[at], rows.shift[at], static_cast<int>(n) == rows.row);
    }
    c.no_clip();
}

bool Shell::shown(Canvas& c, const std::string& url, int w, int h, const Place& at) {
    const int x = static_cast<int>(std::lround(at.x)), y = static_cast<int>(std::lround(at.y)), wide = static_cast<int>(std::lround(at.w)), high = static_cast<int>(std::lround(at.h));
    const auto image = images_.get(url, w, h);
    if (!image) {
        c.round(x, y, wide, high, kRound, kCard);
        if (settings_.now.motion && !url.empty()) arriving_.emplace(url, 0);
        return false;
    }
    c.image(x, y, wide, high, *image, kRound);
    const auto came = arriving_.find(url);
    if (came == arriving_.end()) return true;
    if (came->second == 0) came->second = std::max<uint64_t>(1, now_us_);
    const uint64_t age = now_us_ - std::min(now_us_, came->second);
    if (age >= kPictureFadeUs) {
        arriving_.erase(came);
        return true;
    }
    c.round(x, y, wide, high, kRound, kCard, static_cast<int>(256 - 256 * age / kPictureFadeUs));
    fading_ = true;
    return true;
}

bool Shell::picture(Canvas& c, const std::string& url, int x, int y, int w, int h) {
    return shown(c, url, w, h, {static_cast<double>(x), static_cast<double>(y), static_cast<double>(w), static_cast<double>(h)});
}

bool Shell::picture(Canvas& c, const std::string& url, int x, int y, int w, int h, bool here, Place& place) {
    place = {static_cast<double>(x), static_cast<double>(y), static_cast<double>(w), static_cast<double>(h)};
    if (!here) return shown(c, url, w, h, place);
    // As many pixels more on all sides, whatever its shape.
    const auto larger = [&](double by) { return Place{x - by, y - by, w + 2 * by, h + 2 * by}; };
    const double most = kStandsOut * h / 2;
    const Place whole = larger(std::lround(most) + kFocusAway);
    place_focus(static_cast<int>(whole.x), static_cast<int>(whole.y), static_cast<int>(whole.w), static_cast<int>(whole.h));
    place = larger(most * grown_);
    return shown(c, url, w, h, place);
}

// How much of it was seen.
void Shell::draw_seen(Canvas& c, const Place& at, int percent) {
    if (percent <= 0) return;
    const int x = static_cast<int>(std::lround(at.x)) + 12, y = static_cast<int>(std::lround(at.y + at.h)) - 20, wide = static_cast<int>(std::lround(at.w)) - 24;
    c.round(x, y, wide, 8, 4, kBackground, 200);
    c.round(x, y, std::max(8, wide * std::min(percent, 100) / 100), 8, 4, kAccent);
}

void Shell::draw_name(Canvas& c, const std::string& name, const std::string& logo, int x, int bottom, int width, int high, int size, int lines) {
    // Nothing is fetched for what is only passed.
    if (const auto image = images_.logo(logo, width, high, stage_.rests()); image && image->width > 0) return c.image(x, bottom - image->height, *image);
    const auto written = Canvas::wrap(font_, size, one_line(font_, name), c.width() - kMargin - x - 300, static_cast<size_t>(lines));
    int y = bottom - 10 - static_cast<int>(written.size() - 1) * (size + 10);
    for (const auto& line : written) {
        c.text(font_, x, y, size, kText, line);
        y += size + 10;
    }
}

void Shell::place_focus(int x, int y, int w, int h) {
    if (frame_starts_) {
        frame_off_ = {};
        if (frame_there_ && settings_.now.motion && moved_on_ == screen_) {
            frame_off_ = {frame_.x - x, frame_.y - y, frame_.w - w, frame_.h - h};
            if (std::fabs(frame_off_.x) + std::fabs(frame_off_.y) > 1) grown_ = 0;
        }
        frame_starts_ = false;
    }
    frame_ = {x + frame_off_.x, y + frame_off_.y, w + frame_off_.w, h + frame_off_.h};
    frame_drawn_ = true;
}

void Shell::focus_frame(Canvas& c, int radius, int edge) {
    const auto at = [](double v) { return static_cast<int>(std::lround(v)); };
    c.round(at(frame_.x), at(frame_.y), at(frame_.w), at(frame_.h), radius, kAccent, 256, edge);
}

void Shell::follow_motion(double step) {
    if (screen_ != entered_) {
        entered_ = screen_;
        enter_ = settings_.now.motion ? kEnter : 0;
    }
    dirty_ |= move(enter_, 0, step);
    dirty_ |= move(menu_away_, 0, step);
    if (grown_ < 1) {
        grown_ = 1 - (1 - grown_) * (1 - step);
        if (grown_ > 0.98) grown_ = 1;
        dirty_ = true;
    }
    for (double* off : {&frame_off_.x, &frame_off_.y, &frame_off_.w, &frame_off_.h}) dirty_ |= move(*off, 0, std::min(1.0, 1.6 * step));
    dirty_ |= fading_;
    if (arriving_.size() > 400) arriving_.clear();  // most of them went by
}

void Shell::draw_wide(Canvas& c, const stremio::Item& item, int x, int top, bool here) {
    const std::string wide = stremio::wide_picture(item);
    // The middle of the poster is better than nothing.
    const bool none = wide.empty() || images_.failed(wide, kWideW, kWideH);
    Place at;
    if (!picture(c, none ? item.poster : wide, x, top, kWideW, kWideH, here, at)) c.text(font_, x + 20, top + kWideH / 2, 26, kMuted, item.name, x + kWideW - 12);
    draw_seen(c, at, item.progress);
    if (here) focus_frame(c);
    const int lower = here ? 6 : 0;
    c.text(font_, x, top + kWideH + 38 + lower, 26, here ? kText : kMuted, item.name, x + kWideW);
    c.text(font_, x, top + kWideH + 66 + lower, 22, kMuted, item.note.empty() ? item.year : tr(item.note), x + kWideW);
}

void Shell::draw_poster(Canvas& c, const stremio::Item& item, int x, int top, bool here) {
    Place at;
    if (!picture(c, item.poster, x, top, kPosterW, kPosterH, here, at)) {
        int line = top + 60;
        for (const auto& text : Canvas::wrap(font_, 26, item.name, kPosterW - 32, 6)) {
            c.text(font_, x + 16, line, 26, kMuted, text, x + kPosterW - 8);
            line += 34;
        }
    }
    const auto seen = seen_.find(item.id);
    draw_seen(c, at, item.progress > 0 ? item.progress : seen != seen_.end() ? seen->second : 0);
    if (screen_ != Screen::Library && kept_.count(item.id) != 0) draw_kept(c, at);
    if (here) focus_frame(c);
    const int lower = here ? 8 : 0;
    c.text(font_, x, top + kPosterH + 38 + lower, 24, here ? kText : kMuted, item.name, x + kPosterW);
    const std::string about = item.note.empty() ? joined({item.year, item.rating.empty() ? "" : "IMDb " + item.rating}, comma()) : tr(item.note);
    c.text(font_, x, top + kPosterH + 64 + lower, 20, here || !item.note.empty() ? kMuted : kFaint, line_start() + about, x + kPosterW);
}

// A ribbon in the corner of what is in the library.
void Shell::draw_kept(Canvas& c, const Place& at) {
    constexpr int kBox = 36, kWide = 14, kHigh = 20, kNotch = 6;
    const int x = static_cast<int>(std::lround(at.x + at.w)) - kBox - 8, y = static_cast<int>(std::lround(at.y)) + 8;
    c.round(x, y, kBox, kBox, 10, kBackground, 215);
    const int left = x + (kBox - kWide) / 2, top = y + (kBox - kHigh) / 2;
    c.rect(left, top, kWide, kHigh - kNotch, kAccent);
    for (int i = 0; i < kNotch; ++i) {
        const int part = kWide / 2 - i;
        c.rect(left, top + kHigh - kNotch + i, part, 1, kAccent);
        c.rect(left + kWide - part, top + kHigh - kNotch + i, part, 1, kAccent);
    }
}

void Shell::draw_tile(Canvas& c, const stremio::Item& item, int x, int top, bool here) {
    Place at;
    picture(c, item.poster, x, top, kTileW, kTileH, here, at);
    const auto of = [](double v) { return static_cast<int>(std::lround(v)); };
    c.round(of(at.x), of(at.y), of(at.w), of(at.h), kRound, kBackground, here ? 110 : 165);
    if (here) focus_frame(c);
    const std::string name = tr(item.name);
    c.text(font_, x + (kTileW - Canvas::measure(font_, 32, name)) / 2, top + kTileH / 2 + 11, 32, kText, name);
}

std::string Shell::filter_name(const Filter& filter) const {
    switch (filter.by) {
        case By::Type: return tr("Type");
        case By::List: return tr("List");
        case By::Genre: return tr("Genre");
        case By::Year: return tr("Year");
        case By::Rating: return tr("Rating");
        case By::Country: return tr("Country");
        case By::Other: break;
    }
    std::string name = filter.name;
    if (!name.empty() && name[0] >= 'a' && name[0] <= 'z') name[0] = static_cast<char>(name[0] - 'a' + 'A');
    return tr(name);
}

std::string Shell::filter_value(const Filter& filter, int option) const {
    const std::string& shown = filter.shown[static_cast<size_t>(option)];
    if (shown.empty()) return tr("All");
    if (filter.by == By::Type) return tr(type_name(shown));
    if (filter.by == By::Rating) return isolated("IMDb " + shown + "+");
    if (filter.by == By::List) return line_start() + tr(shown.substr(0, shown.find('\n'))) + dot() + isolated(shown.substr(shown.find('\n') + 1));
    return tr(shown);
}

void Shell::draw_filters(Canvas& c) {
    Grid& g = grid();
    const auto& filters = g.titles.filters();
    const int right = c.width() - kMargin, count = static_cast<int>(filters.size());
    struct Shown {
        std::string name, value;
        int name_wide, wide;
    };
    std::vector<Shown> all;
    for (const Filter& f : filters) {
        const std::string name = filter_name(f);
        // The name of a list says enough.
        const std::string value = f.by == By::List ? tr(f.shown[static_cast<size_t>(f.at)].substr(0, f.shown[static_cast<size_t>(f.at)].find('\n'))) : filter_value(f, f.at);
        const int name_wide = Canvas::measure(font_, 22, name);
        all.push_back({name, value, name_wide, 20 + name_wide + 14 + std::min(240, Canvas::measure(font_, 26, value) + 4) + 20});
    }
    // The first ones go when there is no room for the one with the focus.
    int first = 0;
    const auto end_of = [&](int from, int to) {
        int x = kRowsLeft;
        for (int i = from; i <= to && i < count; ++i) x += all[static_cast<size_t>(i)].wide + 14;
        return x - 14;
    };
    while (first < g.filter && end_of(first, g.filter) > right) ++first;
    int x = kRowsLeft;
    for (int i = first; i < count; ++i) {
        const Shown& f = all[static_cast<size_t>(i)];
        if (x + f.wide > c.width()) break;
        const bool here = g.on_filters && i == g.filter;
        const bool narrows = filters[static_cast<size_t>(i)].by != By::Type && filters[static_cast<size_t>(i)].by != By::List && !filters[static_cast<size_t>(i)].values[static_cast<size_t>(filters[static_cast<size_t>(i)].at)].empty();
        c.round(x, kFilterTop, f.wide, kFilterHigh, kRound, here ? kAccent : kCard);
        if (narrows && !here) c.round(x, kFilterTop, f.wide, kFilterHigh, kRound, kAccent, 256, 3);
        c.text(font_, x + 20, kFilterTop + 35, 22, here ? kText : kMuted, f.name);
        c.text(font_, x + 20 + f.name_wide + 14, kFilterTop + 36, 26, kText, f.value, x + f.wide - 16);
        x += f.wide + 14;
    }
}

void Shell::draw_choice(Canvas& c) {
    Grid& g = grid();
    const Filter& f = g.titles.filters()[static_cast<size_t>(g.filter)];
    constexpr int kWidth = 560, kTop = 60;
    const int count = static_cast<int>(f.values.size()), first = first_shown(g.option, count, kOptionRows), x = (c.width() - kWidth) / 2;
    const int rows = std::min(count, kOptionRows);
    c.shade(0, 0, c.width(), c.height(), 0, 150);
    c.round(x, kTop, kWidth, 84 + rows * kOptionRow + 16, kRound + 6, kCard);
    c.text(font_, x + 32, kTop + 54, 32, kText, filter_name(f));
    if (count > kOptionRows) {
        const std::string place = tr(std::to_string(g.option + 1) + " of " + std::to_string(count));
        c.text(font_, x + kWidth - 32 - Canvas::measure(font_, 22, place), kTop + 52, 22, kFaint, place);
    }
    for (int n = 0; n < rows; ++n) {
        const int i = first + n, y = kTop + 84 + n * kOptionRow;
        if (i == g.option) {
            c.round(x + 10, y, kWidth - 20, kOptionRow, 10, kAccent);
        }
        c.text(font_, x + 32, y + 36, 26, i == g.option ? kText : i == f.at ? kGood : kMuted, filter_value(f, i), x + kWidth - 24);
    }
}

void Shell::draw_grid(Canvas& c) {
    Grid& g = grid();
    const auto& items = g.titles.items();
    const bool search = screen_ == Screen::Search, waiting = !g.titles.there() || g.titles.progress() != Progress::Ready;
    const bool failed = g.titles.progress() == Progress::Failed;
    c.rect(0, 0, c.width(), c.height(), kBackground);
    const int end = c.text(font_, kRowsLeft, 56, 34, kText, tr(search ? "Search" : screen_ == Screen::Library ? "Library" : screen_ == Screen::History ? "Watch history" : "Discover"));
    // How many there are; with more to come nobody knows.
    std::string count;
    if (!items.empty() && failed) count = tr("Could not be loaded");
    else if (!items.empty()) count = tr(std::to_string(items.size()) + (g.titles.more() ? " so far" : items.size() == 1 ? " title" : " titles"));
    const int count_x = c.width() - kMargin - Canvas::measure(font_, 24, count);
    c.text(font_, count_x, 56, 24, failed ? kBad : kFaint, count);
    if (search) c.text(font_, end + 20, 56, 28, kMuted, query_, count_x - 24);
    draw_filters(c);

    const int bottom = c.height() - kFooter, each = kPosterW + kGap;
    if (!items.empty() && !g.on_filters) {
        const stremio::Item& item = *items[static_cast<size_t>(g.at)];
        std::vector<std::string> parts;
        for (const auto& genre : item.genres) parts.push_back(tr(genre));
        std::vector<std::string> made;
        for (const auto& country : item.countries) made.push_back(tr(country));
        const std::string facts = joined({one_line(font_, item.name), item.year, item.rating.empty() ? "" : "IMDb " + item.rating, joined(parts, comma()), joined(made, comma())}, dot());
        c.text(font_, kRowsLeft, 172, 24, kBusy, line_start() + facts, c.width() - kMargin);
    }
    c.clip(0, kGridTop - 20, c.width(), bottom - kGridTop + 20);
    const auto draw_one = [&](int n, bool here) {
        const int top = kGridTop + n / kGridColumns * kGridRow - static_cast<int>(std::lround(g.scroll - enter_));
        if (top + kGridRow <= kGridTop - 20 || top >= bottom) return top < bottom;
        draw_poster(c, *items[static_cast<size_t>(n)], kRowsLeft + n % kGridColumns * each, top, here);
        return true;
    };
    const int focus = g.on_filters ? -1 : g.at;
    for (int n = 0; n < static_cast<int>(items.size()); ++n)
        if (n != focus && !draw_one(n, false)) break;
    if (focus >= 0 && focus < static_cast<int>(items.size())) draw_one(focus, true);  // over the others
    if (items.empty() && waiting && !failed && !g.titles.narrowed())
        for (int n = 0; n < 2 * kGridColumns; ++n) c.round(kRowsLeft + n % kGridColumns * each, kGridTop + n / kGridColumns * kGridRow, kPosterW, kPosterH, kRound, kCard);
    c.no_clip();
    if (items.empty()) {
        const bool looking = waiting || (g.titles.more() && g.by_itself < kPagesByItself);
        const bool none = keeps() && !g.titles.narrowed(), here = !account_ || account_->user.empty();
        const std::string nothing = !none ? "Nothing found" : screen_ == Screen::Library ? "Empty. Triangle on the page of a film or series puts it here."
                                                          : here ? "Nothing yet. What you play is listed here, on this console only." : "Nothing yet. What you play is listed here.";
        c.text(font_, kRowsLeft, none ? 172 + 40 : 172, none ? 32 : 26, failed ? kBad : kMuted, tr(failed ? "Could not be loaded" : looking ? "Loading..." : nothing));
        if (!waiting && !looking && g.titles.more()) c.text(font_, kRowsLeft, kGridTop + 60, 28, kMuted, tr("Down looks further. Titles so far: " + std::to_string(g.titles.looked())));
    }
    const int rows = (static_cast<int>(items.size()) + kGridColumns - 1) / kGridColumns;
    draw_position(c, kGridTop, 2 * kGridRow - 60, std::clamp(g.at / kGridColumns - 1, 0, std::max(0, rows - 2)), 2, rows);

    std::vector<std::pair<std::string, std::string>> hints;
    if (g.choosing) {
        hints = {{"Cross", "Choose"}, {"Circle", "Back"}};
    } else {
        const bool on_filters = g.on_filters || items.empty();
        hints.push_back({"Cross", failed && items.empty() ? "Try again" : on_filters ? "Choose" : "Open"});
        if (keeps() && !on_filters) hints.push_back({"Square", "Remove"});
        else if (!on_filters) hints.push_back({"Square", kept_.count(items[static_cast<size_t>(g.at)]->id) ? "Out of the library" : "Into the library"});
        else if (g.titles.narrowed()) hints.push_back({"Square", "Without filters"});
        hints.push_back({"Triangle", search ? "New search" : "Search"});
        hints.push_back({"Options", "Menu"});
        hints.push_back({"Circle", !on_filters && g.at >= kGridColumns ? "To the filters" : "Back"});
    }
    if (g.choosing) draw_choice(c);
    draw_hints(c, hints, kRowsLeft);
    if (!g.choosing) draw_side(c);
}

void Shell::draw_row(Canvas& c, const stremio::Row& row, int y, int column, double shift, bool focused) {
    const bool wide = row.type == stremio::kContinue, for_you = row.type == stremio::kForYou, tile = row.type == stremio::kGenres;
    const int end = c.text(font_, kRowsLeft, y + 40, 32, focused ? kText : kMuted,
                           wide || for_you || tile ? tr(row.title) : line_start() + tr(row.title) + dot() + tr(type_name(row.type)));
    std::string about = row.addon;
    if (for_you) {
        std::vector<std::string> genres;
        for (size_t from = 0; from < row.addon.size();) {
            const size_t to = std::min(row.addon.find('\n', from), row.addon.size());
            genres.push_back(tr(row.addon.substr(from, to - from)));
            from = to + 1;
        }
        about = line_start() + tr("From what you watched") + ": " + joined(genres, comma());
    }
    c.text(font_, end + 24, y + 40, 24, kFaint, about, c.width() - kMargin - 160);
    if (focused && !row.items.empty()) {
        const std::string place = tr(std::to_string(column + 1) + " of " + std::to_string(row.items.size()));
        c.text(font_, c.width() - kMargin - Canvas::measure(font_, 24, place), y + 40, 24, kFaint, place);
    }
    const int top = y + kRowTitle, each = each_wide(row);
    if (row.items.empty()) {
        if (row.progress == Progress::Failed) {
            const bool lost = row.error.find("HTTP ") == std::string::npos;
            const int high = lost ? 160 : 120;
            c.rect(kRowsLeft, top, c.width() - kRowsLeft - kMargin, high, kCard);
            if (focused) c.rect(kRowsLeft, top, 8, high, kAccent);
            c.text(font_, kRowsLeft + 36, top + 52, 30, kBad, tr("Could not be loaded"));
            c.text(font_, kRowsLeft + 36, top + 92, 24, kMuted, one_line(font_, tr(lost ? "No answer from the internet, or this server is away" : row.error)), c.width() - kMargin - 36);  // the log says more
            if (lost) c.text(font_, kRowsLeft + 36, top + 132, 24, kFaint, tr("It is tried again by itself. Films from USB do not need the internet."), c.width() - kMargin - 36);
            return;
        }
        for (int x = kRowsLeft; x < c.width(); x += each) c.round(x, top, kPosterW, kPosterH, kRound, kCard);
        return;
    }
    const auto draw_one = [&](int i, bool here) {
        const int x = kRowsLeft + i * each - static_cast<int>(std::lround(shift));
        if (x + each <= kSide || x >= c.width()) return;
        const stremio::Item& item = row.items[static_cast<size_t>(i)];
        if (tile) draw_tile(c, item, x, top, here);
        else if (wide) draw_wide(c, item, x, top, here);
        else draw_poster(c, item, x, top, here);
    };
    for (int i = 0; i < static_cast<int>(row.items.size()); ++i)
        if (!focused || i != column) draw_one(i, false);
    if (focused) draw_one(column, true);  // over the others
}

std::string Shell::title_facts() const {
    std::vector<std::string> facts{details_->year, details_->runtime};
    if (const int minutes = stremio::stated_minutes(details_->runtime); arabic() && minutes > 0) facts[1] = tr(std::to_string(minutes) + " min");
    if (!details_->rating.empty()) facts.push_back("IMDb " + details_->rating);
    std::vector<std::string> genres;
    for (const auto& genre : details_->genres) genres.push_back(tr(genre));
    facts.push_back(joined(genres, comma()));
    return joined(facts, dot());
}

// The poster stands in when there is no wide picture.
std::string Shell::backdrop_url() const {
    const bool ready = title_ready();
    const std::string wide = ready && !details_->background.empty() ? details_->background : stremio::wide_picture(title_);
    if (!wide.empty() && !images_.failed(wide, kScreenW, kScreenH)) return wide;
    return !ready && wide.empty() ? "" : ready && !details_->poster.empty() ? details_->poster : title_.poster;
}

std::shared_ptr<const Image> Shell::backdrop() { return images_.get(backdrop_url(), kScreenW, kScreenH); }

void Shell::draw_title(Canvas& c) {
    const bool ready = title_ready(), front = !ready || (!shows_episodes() && !sources_open_);
    stage_.draw(c, images_);
    backdrop();  // stays in memory for the player's first page

    constexpr int kTop = 84;
    const std::string poster = ready && !details_->poster.empty() ? details_->poster : title_.poster;
    const auto image = images_.get(poster, kPosterW, kPosterH);
    // The small one is in memory already when the list used another address.
    const auto shown = image ? image : images_.get(title_.poster, kPosterW, kPosterH);
    if (shown) c.image(kMargin, kTop, kPosterW, kPosterH, *shown, kRound);
    else c.round(kMargin, kTop, kPosterW, kPosterH, kRound, kCard);

    const int x = kMargin + kPosterW + 48, right = c.width() - kMargin, wide = std::min(right, x + 1080);
    draw_name(c, ready && !details_->name.empty() ? details_->name : title_.name, ready && !details_->logo.empty() ? details_->logo : stremio::logo_picture(title_), x, kTop + 106, kLogoW, kLogoH, 56, 1);
    int y = kTop + 150;
    // Of the chosen episode, if the add-on has it.
    const stremio::Video* chosen = nullptr;
    if (ready && !episode_.empty())
        for (const auto& v : details_->videos)
            if (v.id == episode_) chosen = &v;
    if (chosen) {
        c.text(font_, x, y, 32, kText, episode_name_, right);
        y += 44;
    }
    if (ready) {
        c.text(font_, x, y, 28, kBusy, line_start() + title_facts(), right);
        y += 44;
        const std::string& about = chosen && !chosen->overview.empty() ? chosen->overview : details_->description;
        for (const auto& line : Canvas::wrap(font_, 26, about, wide - x, chosen ? 2 : 3)) {
            c.text(font_, x, y, 26, kText, line, wide);
            y += 36;
        }
        if (!details_->cast.empty() && !chosen) c.text(font_, x, y + 6, 24, kMuted, line_start() + tr("With") + " " + joined(details_->cast, comma()), wide);
        if (!details_->meta_error.empty()) c.text(font_, x, y, 28, kBad, one_line(font_, tr(details_->meta_error)), right);
    } else {
        c.text(font_, x, y, 28, kMuted, tr("Loading..."));
    }
    const int list = kTop + kPosterH + 76 + static_cast<int>(std::lround(enter_));
    const std::pair<std::string, std::string> keep{"Triangle", ready && details_->saved ? "Out of the library" : "Into the library"};
    if (ready && shows_episodes()) {
        draw_episodes(c, list);
        const auto shown = episodes();
        const bool unseen = shown.empty() || !shown[static_cast<size_t>(episode_at_)]->watched;
        draw_hints(c, {{"Cross", "Choose"}, {"Left/Right", "Season"}, {"Square", unseen ? "Mark as seen" : "Not seen"}, keep, {"Circle", "Back"}});
    } else if (front) {
        if (ready) draw_front(c);
        std::vector<std::pair<std::string, std::string>> hints{{"Cross", on_similar_ ? "Open" : "Choose"}};
        if (title_failed() && !on_similar_) hints.push_back({"R1", "Ask the add-ons again"});
        if (ready) hints.push_back(keep);
        hints.push_back({"Circle", "Back"});
        draw_hints(c, hints);
    } else {
        draw_streams(c, list);
        if (const uint64_t at = resume_ms(); at > 0)
            draw_hints(c, {{"Cross", "Continue from " + clock_text(at)}, {"Square", "From the beginning"}, keep, {"Circle", "Back"}});
        else if (title_failed() && details_->streams.empty()) draw_hints(c, {{"Cross", "Try again"}, {"Circle", "Back"}});
        else if (title_failed()) draw_hints(c, {{"Cross", "Play"}, {"R1", "Ask the add-ons again"}, keep, {"Circle", "Back"}});
        else draw_hints(c, {{"Cross", "Play"}, keep, {"Circle", "Back"}});
    }
}

namespace {
// Only what the add-on says.
// What was seen of a source here, "" for nothing worth telling.
std::string tested_text(const Outcome& o) {
    if (o.wrong) return tr("Not this film");
    const std::string how = !o.started ? "Did not start here" : o.gave_up || (o.stalls >= 3 && o.stalls > o.watched_s / 300) ? "Too slow here" : o.watched_s >= 60 ? "Played well here" : "";
    if (how.empty() || o.speed_mbit <= 0) return tr(how);
    char speed[32];
    std::snprintf(speed, sizeof speed, "%.1f Mbit/s", o.speed_mbit);
    return tr(how + ", " + speed);
}

std::string stream_facts(const stremio::Stream& s, double rate) {
    std::vector<std::string> parts{s.height ? std::to_string(s.height) + "p" : tr("unknown quality")};
    if (s.height > stremio::kMostHeight) parts.push_back(tr("too large for this console"));
    parts.push_back(s.codec.empty() ? s.format : tr(s.codec + ": this console cannot play it"));
    parts.push_back(tr(s.flaw));
    char text[48] = "";
    if (rate > 0) std::snprintf(text, sizeof text, "about %.1f Mbit/s", rate), parts.push_back(tr(text));
    if (s.size >= 1000000000) std::snprintf(text, sizeof text, "%.1f GB", static_cast<double>(s.size) / 1e9), parts.push_back(text);
    else if (s.size > 0) std::snprintf(text, sizeof text, "%.0f MB", static_cast<double>(s.size) / 1e6), parts.push_back(text);
    if (s.sharing >= 0) parts.push_back(tr(std::to_string(s.sharing) + " sharing"));
    return joined(parts, comma());
}
}  // namespace

std::vector<SourceChoice> Shell::sources() const {
    if (screen_ != Screen::Title || !title_ready()) return {};
    auto of = *details_;
    if (const auto fresh = library_.details(); fresh->id == of.id && fresh->type == of.type && fresh->video == of.video && !fresh->streams.empty()) {
        of = *fresh;
        stremio::order_streams(of.streams, settings_.now.streams, settings_.now.quality);
    }
    auto left = tried_;
    left.push_back(played_.url);
    const int best = suggestion(of, left);
    std::vector<SourceChoice> all;
    for (size_t i = 0; i < of.streams.size(); ++i) {
        const auto& s = of.streams[i];
        // What this console cannot show is no choice in the middle of a film.
        if (s.url.empty() || !s.codec.empty() || s.height > stremio::kMostHeight) continue;
        SourceChoice c;
        c.url = s.url, c.name = one_line(font_, s.name.empty() ? s.addon : s.name);
        c.addon = joined({s.addon, tr(s.server ? "through your server" : s.torrent ? "torrent" : "")}, comma());
        c.facts = line_start() + stream_facts(s, stremio::needed_rate(s, stremio::stated_minutes(of.runtime)));
        if (const auto at = tested_.find(s.url); at != tested_.end()) {
            c.tested = tested_text(at->second);
            c.did_well = at->second.started && !at->second.gave_up && !at->second.wrong;
        }
        c.suggested = static_cast<int>(i) == best;
        all.push_back(std::move(c));
    }
    return all;
}

void Shell::play_source(const std::string& url, uint64_t at_ms) {
    if (screen_ != Screen::Title) return;
    stream_chosen_ = true;
    take_content();  // it may have come during the film
    if (!title_ready()) return;
    const auto& all = details_->streams;
    const auto at = std::find_if(all.begin(), all.end(), [&](const auto& s) { return s.url == url; });
    if (at == all.end()) return show_message("This source is not there any more.");
    stream_at_ = static_cast<int>(at - all.begin());
    play(false);
    if (action_.kind == Action::Kind::Play) action_.start_ms = at_ms;
    dirty_ = true;
}

// Beside a list that is longer than the screen: which part of it is seen.
void Shell::draw_front(Canvas& c) {
    constexpr int kHigh = 68;
    const int kTop = 424 + static_cast<int>(std::lround(enter_));
    const auto all = choices();
    const int at = std::clamp(choice_at_, 0, static_cast<int>(all.size()) - 1);
    const bool current = episode_.empty() || details_->video == episode_;
    const auto& streams = details_->streams;
    int x = kMargin;
    for (int i = 0; i < static_cast<int>(all.size()); ++i) {
        std::string text;
        switch (all[static_cast<size_t>(i)]) {
            case Choice::Play: text = resume_ms() > 0 ? "Continue from " + clock_text(resume_ms()) : current && streams.empty() && title_failed() ? "Try again" : "Play"; break;
            case Choice::FromStart: text = "From the beginning"; break;
            case Choice::Sources: text = current && !streams.empty() ? "Sources: " + std::to_string(streams.size()) : "Sources"; break;
            case Choice::Keep: text = details_->saved ? "Out of the library" : "Into the library"; break;
        }
        const bool here = i == at && !on_similar_;
        text = tr(text);
        const int wide = std::max(200, Canvas::measure(font_, 28, text) + 64);
        c.round(x, kTop, wide, kHigh, kRound, here ? kAccent : kCard);
        c.text(font_, x + (wide - Canvas::measure(font_, 28, text)) / 2, kTop + 44, 28, here || i == 0 ? kText : kMuted, text);
        x += wide + 20;
    }
    // What "Play" would take.
    const bool loading = !current || details_->streams_loading || details_->meta_loading;
    const int next = !stream_chosen_ && suggested_ >= 0 ? suggested_ : stream_at_;
    std::string line = tr(loading ? "Still looking for sources..." : "None of your add-ons has a stream for this title.");
    Color color = loading ? kMuted : kBad;
    if (current && next < static_cast<int>(streams.size())) {
        const stremio::Stream& s = streams[static_cast<size_t>(next)];
        const bool playable = !s.url.empty();
        const std::string lead = s.last ? tr("Last time") + ": " : next == suggested_ ? tr("Recommended") + ": " : "";
        line = playable ? line_start() + lead + stream_facts(s, stremio::needed_rate(s, stremio::stated_minutes(details_->runtime))) + dot() + isolated(s.addon)
                        : tr("None of these " + std::to_string(streams.size()) + " can be played here");
        color = playable ? kGood : loading ? kMuted : kBad;
        // Why it is not what was wished for.
        const int wish = settings_.now.quality;
        if (playable && !loading && next == suggested_ && !s.last && stremio::away_from(wish, s.height) != 0) {
            const bool there = std::any_of(streams.begin(), streams.end(), [wish](const auto& o) { return !o.url.empty() && o.height > 0 && stremio::away_from(wish, o.height) == 0; });
            line += dot() + tr((there ? "Not recommended here: " : "Not found: ") + std::to_string(wish) + "p");
        }
    }
    c.text(font_, kMargin, kTop + kHigh + 44, 24, color, line, c.width() - kMargin);

    bool good = false;
    if (const std::string text = about_subtitles(good); !text.empty()) c.text(font_, kMargin, kTop + kHigh + 78, 22, good ? kGood : kMuted, tr(text), c.width() - kMargin);

    if (similar_.empty()) return;
    const int title = kTop + kHigh + 128, top = title + 28, each = kPosterW + kGap;
    c.text(font_, kMargin, title, 30, on_similar_ ? kText : kMuted, tr("More like this"));
    const auto draw_one = [&](int i, bool here) {
        const int left = kMargin + i * each - static_cast<int>(std::lround(similar_shift_));
        if (left + kPosterW <= 0 || left >= c.width()) return;
        draw_poster(c, similar_[static_cast<size_t>(i)], left, top, here);
    };
    for (size_t i = 0; i < similar_.size(); ++i) {
        if (!on_similar_ || static_cast<int>(i) != similar_at_) draw_one(static_cast<int>(i), false);
    }
    if (on_similar_) draw_one(similar_at_, true);  // over the others
}

void Shell::draw_position(Canvas& c, int top, int height, int first, int room, int count) {
    if (count <= room) return;
    const int x = c.width() - kMargin + 16, size = std::max(24, height * room / count);
    c.rect(x, top, 6, height, kCard);
    c.rect(x, top + (height - size) * first / (count - room), 6, size, kAccent);
}

void Shell::draw_streams(Canvas& c, int y) {
    const int right = c.width() - kMargin;
    // After an episode was chosen, the old list is still there for a moment.
    const bool current = episode_.empty() || details_->video == episode_;
    const bool loading = details_->streams_loading || details_->meta_loading || !current;
    const auto& streams = details_->streams;
    const auto playable_ones = std::count_if(streams.begin(), streams.end(), [](const auto& s) { return !s.url.empty(); });
    const auto silent = details_->streams_failed.size();
    std::string state;
    if (loading) {
        state = tr("Loading...");
    } else {
        const std::string all = std::to_string(streams.size());
        std::vector<std::string> parts;
        if (!streams.empty())
            parts.push_back(tr(playable_ones ? std::to_string(playable_ones) + " of " + all + " can be played here" : "None of these " + all + " can be played here"));
        if (silent)
            parts.push_back(tr("no answer from " + (silent < 3 ? joined(details_->streams_failed, comma()) : std::to_string(silent) + " add-ons")));
        state = joined(parts, comma());
    }
    const int state_x = right - Canvas::measure(font_, 24, state);
    c.text(font_, state_x, y, 24, loading || playable_ones ? kMuted : kBad, state);
    c.text(font_, kMargin, y, 32, kText, episode_.empty() ? tr("Streams") : episode_name_, state_x - 32);
    y += 24;
    if (!current) return;
    if (streams.empty()) {
        if (!loading) c.text(font_, kMargin, y + 56, 28, kMuted, tr("None of your add-ons has a stream for this title."));
        return;
    }
    const int count = static_cast<int>(streams.size()), first = first_shown(stream_at_, count, kListRows);
    draw_position(c, y, kListRows * (kListRow + kListGap) - kListGap, first, kListRows, count);
    for (int i = first; i < std::min(count, first + kListRows); ++i, y += kListRow + kListGap) {
        const stremio::Stream& s = streams[static_cast<size_t>(i)];
        const bool here = i == stream_at_, playable = !s.url.empty();
        c.round(kMargin, y, right - kMargin, kListRow, kRound, here ? kCardFocus : kCard);
        if (here) c.round(kMargin + 10, y + 18, 6, kListRow - 36, 3, kAccent);
        const Color faint = here ? kMuted : kFaint;
        const std::string side = line_start() + (playable ? joined({s.addon, tr(s.server ? "through your server" : s.torrent ? "torrent" : "")}, comma()) : isolated(s.addon) + line_start() + ": " + tr(s.reason));
        const int side_x = right - 28 - Canvas::measure(font_, 24, side);
        c.text(font_, side_x, y + 36, 24, playable ? kGood : faint, side);
        c.text(font_, kMargin + 32, y + 36, 28, playable ? kText : faint, one_line(font_, s.name.empty() ? s.addon : s.name),
               side_x - 24);
        const bool best = i == suggested_;
        const std::string facts = playable ? line_start() + (best ? tr(s.last ? "Last time" : "Recommended") + ": " : "") +
                                                 stream_facts(s, best ? stremio::needed_rate(s, stremio::stated_minutes(details_->runtime)) : 0) : "";
        int facts_x = right - 28 - Canvas::measure(font_, 22, facts);
        if (const auto at = tested_.find(s.url); playable && at != tested_.end())
            if (const std::string text = tested_text(at->second); !text.empty()) {
                const int x = facts_x - 32 - Canvas::measure(font_, 22, text);
                c.text(font_, x, y + 68, 22, at->second.started && !at->second.gave_up && !at->second.wrong ? kGood : kBad, text);
                facts_x = x;
            }
        c.text(font_, kMargin + 32, y + 68, 22, playable ? kMuted : faint, one_line(font_, s.description), facts_x - 24);
        if (playable) c.text(font_, right - 28 - Canvas::measure(font_, 22, facts), y + 68, 22, s.height > stremio::kMostHeight || !s.codec.empty() ? kBad : best ? kGood : kMuted, facts);
    }
}

void Shell::draw_episodes(Canvas& c, int y) {
    const auto list = episodes();
    const int right = c.width() - kMargin;
    const auto seen_ones = std::count_if(list.begin(), list.end(), [](const auto* v) { return v->watched; });
    const std::string state = joined({tr(std::to_string(list.size()) + (list.size() == 1 ? " episode" : " episodes")), seen_ones ? tr(std::to_string(seen_ones) + " seen") : ""}, comma());
    const int state_x = right - Canvas::measure(font_, 24, state);
    c.text(font_, state_x, y, 24, kMuted, state);
    // The seasons side by side, the chosen one in the middle if there are many.
    constexpr int kTabs = 7;
    const int seasons = static_cast<int>(seasons_.size()), from = first_shown(static_cast<int>(season_), seasons, kTabs);
    int x = kMargin;
    for (int i = from; i < std::min(seasons, from + kTabs); ++i) {
        const int number = seasons_[static_cast<size_t>(i)];
        const bool here = i == static_cast<int>(season_);
        const std::string name = tr(number > 0 ? "Season " + std::to_string(number) : seasons == 1 ? "Videos" : "Specials");
        const int wide = Canvas::measure(font_, 28, name);
        if (x + wide > state_x - 40) break;
        c.text(font_, x, y, 28, here ? kText : kMuted, name);
        if (here) c.rect(x, y + 10, wide, 4, kAccent);
        x += wide + 44;
    }
    y += 28;
    const int count = static_cast<int>(list.size()), first = first_shown(episode_at_, count, kEpisodeRows);
    draw_position(c, y, kEpisodeRows * (kEpisodeRow + kListGap) - kListGap, first, kEpisodeRows, count);
    for (int i = first; i < std::min(count, first + kEpisodeRows); ++i, y += kEpisodeRow + kListGap) {
        const stremio::Video& v = *list[static_cast<size_t>(i)];
        const bool here = i == episode_at_;
        c.round(kMargin, y, right - kMargin, kEpisodeRow, kRound, here ? kCardFocus : kCard);
        const std::string number = v.episode > 0 ? std::to_string(v.episode) : "";
        const bool shown = !v.thumbnail.empty() && picture(c, v.thumbnail, kMargin, y, kThumbW, kThumbH);
        if (!shown) c.text(font_, kMargin + (kThumbW - Canvas::measure(font_, 40, number)) / 2, y + 74, 40, kFaint, number);
        if (here) {
            place_focus(kMargin - kFocusAway, y - kFocusAway + 3, right - kMargin + 2 * kFocusAway, kEpisodeRow + 2 * kFocusAway - 6);
            focus_frame(c);
        }
        const std::string side = joined({v.watched ? tr("Seen") : "", v.released}, comma());
        const int side_x = right - 28 - Canvas::measure(font_, 24, side), left = kMargin + kThumbW + 32;
        c.text(font_, side_x, y + 40, 24, v.watched ? kGood : kFaint, side);
        c.text(font_, left, y + 40, 28, v.watched ? kMuted : kText, (number.empty() ? "" : number + ".  ") + v.title, side_x - 24);
        int line_y = y + 74;
        for (const auto& line : Canvas::wrap(font_, 22, one_line(font_, v.overview), right - 40 - left, 2)) {
            c.text(font_, left, line_y, 22, kMuted, line);
            line_y += 30;
        }
    }
}

void Shell::draw_heading(Canvas& c, const std::string& title, const std::string& more) {
    c.rect(0, 0, c.width(), c.height(), kBackground);
    const int end = c.text(font_, kMargin, 92, 46, kText, tr(title));
    c.text(font_, end + 28, 92, 28, kMuted, tr(more), c.width() - kMargin);
}

int Shell::draw_line(Canvas& c, int n, bool here, int each) {
    const int y = kListTop + 16 + n * each;
    c.round(kMargin, y, c.width() - 2 * kMargin, each - 10, kRound, here ? kCardFocus : kCard);
    if (here) c.round(kMargin + 10, y + 22, 6, each - 54, 3, kAccent);
    return y + each / 2 - 12;
}

void Shell::draw_addons(Canvas& c) {
    draw_heading(c, "Add-ons", "They bring the lists, the streams and the subtitles");
    const int right = c.width() - kMargin - 28, count = addon_lines(), first = first_shown(addon_at_, count, kAddonRows);
    draw_position(c, kListTop + 16, kAddonRows * 116 - 10, first, kAddonRows, count);
    const auto action = [&](int y, const char* name, const char* more) {
        c.text(font_, kMargin + 32, y, 30, kText, tr(name));
        c.text(font_, kMargin + 32, y + 38, 22, kMuted, tr(more), right);
    };
    const int added = addons_ ? static_cast<int>(addons_->installed.size()) : 0;
    for (int i = first; i < std::min(count, first + kAddonRows); ++i) {
        const int y = draw_line(c, i - first, i == addon_at_);
        if (i == 0) {
            action(y, "Add by address", "Type it with the keyboard of the console, a USB keyboard works too");
        } else if (i == 1) {
            action(y, "Add from the file addon.txt", "For long addresses: put one into /data/stremio-ps4/addon.txt, for example with FTP");
        } else if (i - 2 >= added) {
            action(y, "Put the first add-ons back", "Installs those that came with the application and were removed");
        } else {
            const stremio::Addon& a = addons_->installed[static_cast<size_t>(i - 2)];
            const std::string side = a.is_protected ? tr("Always installed") : server_name(a.url);
            const int side_x = right - Canvas::measure(font_, 22, side);
            c.text(font_, side_x, y, 22, kFaint, side);
            const int end = c.text(font_, kMargin + 32, y, 30, kText, one_line(font_, a.name), side_x - 160);
            c.text(font_, end + 16, y, 22, kFaint, a.version, side_x - 24);
            const std::string offers = offers_text(a), text = one_line(font_, a.description);
            c.text(font_, kMargin + 32, y + 38, 22, kMuted, line_start() + joined({offers, text}, dot()), right);
        }
    }
    const int at = addon_at_ - 2;
    const bool removable = at >= 0 && at < added && !addons_->installed[static_cast<size_t>(at)].is_protected;
    if (at >= 0 && at < added) {
        if (removable) draw_hints(c, {{"Square", "Remove"}, {"Triangle", "Add"}, {"Circle", "Back"}});
        else draw_hints(c, {{"Triangle", "Add"}, {"Circle", "Back"}});
    } else {
        draw_hints(c, {{"Cross", at < 0 ? "Add" : "Put back"}, {"Circle", "Back"}});
    }
}

void Shell::draw_addon(Canvas& c) {
    draw_heading(c, "Add an add-on", "");
    const int right = c.width() - kMargin;
    if (!addon_ || (!addon_->found && addon_->error.empty())) {
        c.text(font_, kMargin, 220, 34, kMuted, tr("Asking..."));
        return draw_hints(c, {{"Circle", "Back"}});
    }
    if (!addon_->found) {
        c.text(font_, kMargin, 220, 34, kBad, tr("No add-on was found"));
        c.text(font_, kMargin, 270, 26, kMuted, one_line(font_, tr(addon_->error)), right);
        return draw_hints(c, {{"Circle", "Back"}});
    }
    const stremio::Addon& a = addon_->addon;
    c.text(font_, kMargin, 230, 52, kText, one_line(font_, a.name), right);
    c.text(font_, kMargin, 284, 26, kFaint, joined({a.version, server_name(a.url)}, dot()), right);
    c.text(font_, kMargin, 340, 28, kBusy, tr("Has: " + offers_text(a)), right);
    int y = 400;
    for (const auto& line : Canvas::wrap(font_, 28, a.description, right - kMargin, 7)) {
        c.text(font_, kMargin, y, 28, kText, line);
        y += 38;
    }
    y += 40;
    const char* const text = addon_->installed ? "It is installed already."
        : !addon_->needs_configuration && account_ && !account_->user.empty()
            ? "It is made by others, and learns which titles you open. It goes into your account, on all devices."
        : addon_->needs_configuration ? "It has to be configured first, on its website. Then add the address you get there."
                                      : "It is made by others, and learns which titles you open. Only install what you trust.";
    c.text(font_, kMargin, y, 26, addon_->needs_configuration ? kBad : kMuted, tr(text), right);
    if (addon_->installed || addon_->needs_configuration) return draw_hints(c, {{"Circle", "Back"}});
    draw_hints(c, {{"Cross", installing_ ? "Installing..." : "Install"}, {"Circle", "Back"}});
}

void Shell::draw_account(Canvas& c) {
    draw_heading(c, "Stremio account", "");
    const int right = c.width() - kMargin;
    if (!account_) return;
    const stremio::Account& a = *account_;
    const auto lines = [&](int x, int y, const char* text) {
        for (const auto& line : Canvas::wrap(font_, 28, tr(text), right - x, 4)) {
            c.text(font_, x, y, 28, kMuted, line);
            y += 40;
        }
        return y + 24;
    };
    if (!a.error.empty()) c.text(font_, kMargin, c.height() - kFooter - 40, 26, kBad, one_line(font_, tr(a.error)), right);
    if (a.signing_in) {
        c.text(font_, kMargin, 220, 40, kText, tr("Confirmed. Signing in..."));
        return draw_hints(c, {{"Circle", "Back"}});
    }
    if (!a.user.empty()) {
        c.text(font_, kMargin, 220, 46, kText, a.user, right);
        c.text(font_, kMargin, 280, 30, a.syncing ? kBusy : kGood,
               joined({tr(std::to_string(a.saved) + (a.saved == 1 ? " title" : " titles") + " in the library"), a.syncing ? tr("Exchanging...") : ""}, dot()));
        const int y = lines(kMargin, 360, "The library, the history and the add-ons are those of your account, and the same on your "
                                          "other devices. They are exchanged when the application starts.");
        lines(kMargin, y, "Signing out takes them off this console and tells Stremio to forget its key. The history and add-ons from "
                          "before you signed in come back.");
        return draw_hints(c, {{"Cross", "Exchange now"}, {"Square", "Sign out"}, {"Circle", "Back"}});
    }
    if (a.code.empty()) {
        c.text(font_, kMargin, 220, 40, kText, tr(a.asking ? "Asking for a code..." : "Not signed in"));
        int y = lines(kMargin, 290, "You do not type your password here. The console shows a code, and you confirm it on a phone or "
                                    "computer where you are signed in to Stremio.");
        c.text(font_, kMargin, y, 28, kBusy, tr("The history and add-ons of this console make room for those of your account, until you sign out."), right);
        lines(kMargin, y + 64, "The console talks to Stremio directly. The key it gets is kept in /data/stremio-ps4/core: do not "
                               "share that folder.");
        if (a.asking) return draw_hints(c, {{"Circle", "Back"}});
        return draw_hints(c, {{"Cross", "Sign in"}, {"Circle", "Back"}});
    }
    constexpr int kPicture = 396, kEdge = 28;
    c.rect(kMargin, 190, kPicture + 2 * kEdge, kPicture + 2 * kEdge, 0xFFFFFF);
    if (const auto image = images_.get(a.picture, kPicture, kPicture)) c.image(kMargin + kEdge, 190 + kEdge, *image);
    const int x = kMargin + kPicture + 2 * kEdge + 72;
    c.text(font_, x, 236, 32, kText, tr("Scan this with your phone, or open"), right);
    c.text(font_, x, 296, 44, kBusy, a.address, right);
    c.text(font_, x, 366, 32, kText, tr("and enter"), right);
    c.text(font_, x, 486, 110, kText, a.code, right);
    lines(x, 560, "This page goes on by itself once you have confirmed. Whoever knows the code can use it: do not send photos of it.");
    draw_hints(c, {{"Cross", "New code"}, {"Circle", "Cancel"}});
}

// "USB disk 1 / Series": each part by itself, for names in another script.
static std::string folder_text(const std::string& path) {
    std::string out;
    for (size_t at = 0; at <= path.size();) {
        const size_t end = std::min(path.find(" / ", at), path.size());
        out += line_start() + (at ? " / " : "") + line_start() + isolated(at ? path.substr(at, end - at) : tr(path.substr(0, end)));
        at = end + 3;
    }
    return out;
}

void Shell::draw_films(Canvas& c) {
    draw_heading(c, "Films from USB", !films_ ? "" : films_->in_folder() ? folder_text(films_->where()) : films_->where());
    const int right = c.width() - kMargin - 28;
    const std::vector<Films::Line> none;
    const auto& lines = films_ ? films_->lines() : none;
    if (lines.empty()) {
        if (films_ && films_->searching()) {
            c.text(font_, kMargin, kListTop + 60, 34, kMuted, tr("Searching..."));
            return draw_hints(c, {{"Circle", "Back"}});
        }
        const bool roots = !films_ || films_->at_roots();
        if (!roots && !films_->in_folder()) {
            c.text(font_, kMargin, kListTop + 60, 34, kMuted, tr("No film with these words was found."));
            return draw_hints(c, {{"Triangle", "Look again"}, {"Circle", "Back"}});
        }
        c.text(font_, kMargin, kListTop + 60, 34, kMuted, tr(roots ? "No USB disk with files was found." : "There is no film in this folder."));
        const char* const help = roots ? "Use exFAT or FAT32: the console does not read NTFS. Films can also be copied into /data/stremio-ps4/films, for example with FTP."
                                       : "MKV, MP4, MOV and TS files are listed. The console cannot play AVI and WebM.";
        c.text(font_, kMargin, kListTop + 110, 26, kFaint, tr(help), right);
        return draw_hints(c, {{"Triangle", "Look again"}, {"Circle", "Back"}});
    }
    const int count = static_cast<int>(lines.size()), first = first_shown(film_at_, count, kFilmRows);
    draw_position(c, kListTop + 16, kFilmRows * 116 - 10, first, kFilmRows, count);
    for (int i = first; i < std::min(count, first + kFilmRows); ++i) {
        const Films::Line& l = lines[static_cast<size_t>(i)];
        const int y = draw_line(c, i - first, i == film_at_);
        c.text(font_, kMargin + 32, y, 30, kText, one_line(font_, films_->at_roots() && (l.folder || l.search) ? tr(l.name) : l.name), right);
        std::string more = tr(l.search ? "In all folders of the disks" : "Folder");
        if (!l.folder && !l.search) {
            char size[32];
            if (l.size >= 1000000000) std::snprintf(size, sizeof size, "%.1f GB", static_cast<double>(l.size) / 1e9);
            else std::snprintf(size, sizeof size, "%.0f MB", static_cast<double>(l.size) / 1e6);
            more = l.size == 0 ? tr("Cannot be read") : isolated(size);
            if (l.left_ms > 0) more = line_start() + more + dot() + tr("left at " + clock_text(l.left_ms) + " of " + clock_text(l.length_ms));
            if (l.seen) more = line_start() + more + dot() + tr("Seen");
            if (!l.note.empty()) more = line_start() + more + dot() + folder_text(l.note);
        }
        c.text(font_, kMargin + 32, y + 38, 22, kMuted, more, right);
    }
    const Films::Line& here = lines[static_cast<size_t>(std::min(film_at_, count - 1))];
    if (here.search) draw_hints(c, {{"Cross", "Search"}, {"Circle", "Back"}});
    else if (here.folder) draw_hints(c, {{"Cross", "Open"}, {"Triangle", "Look again"}, {"Circle", "Back"}});
    else if (here.left_ms > 0) draw_hints(c, {{"Cross", "Continue from " + clock_text(here.left_ms)}, {"Square", "From the beginning"}, {"Circle", "Back"}});
    else draw_hints(c, {{"Cross", "Play"}, {"Triangle", "Look again"}, {"Circle", "Back"}});
}

namespace {
constexpr int kSideTop = 112, kSideEach = 74;
}

void Shell::draw_side(Canvas& c) {
    c.shade(0, 0, kSide, c.height(), kBackground, 190);
    const int here = menu_here();
    for (int i = 0; i < kScreens; ++i) {
        const int y = kSideTop + i * kSideEach;
        if (i == here) c.rect(0, y + 10, 6, kSideEach - 28, kAccent);
        draw_icon(c, static_cast<Icon>(i), (kSide - kIconSize) / 2, y + (kSideEach - 8 - kIconSize) / 2, i == here ? kText : kMuted);
    }
}

void Shell::draw_menu(Canvas& c) {
    constexpr int kWidth = 520;
    const int x = -static_cast<int>(std::lround(menu_away_));
    c.shade(kWidth + x, 0, c.width() - kWidth - x, c.height(), 0, 170);
    c.rect(x, 0, kWidth, c.height(), kCard);
    c.text(font_, x + 32, 78, 36, kText, tr("Menu"));
    const int here = menu_here();
    for (int i = 0; i < kMenuCount; ++i) {
        const int y = kSideTop + i * kSideEach;
        if (i == menu_at_) {
            c.round(x + 10, y, kWidth - 20, kSideEach - 8, kRound, kAccent);
        }
        const Color color = i == menu_at_ || i == here ? kText : kMuted;
        draw_icon(c, static_cast<Icon>(i), x + (kSide - kIconSize) / 2, y + (kSideEach - 8 - kIconSize) / 2, color);
        c.text(font_, x + kSide + 8, y + 43, 28, color, tr(kMenu[i]), x + kWidth - 20);
    }
    draw_hints(c, {{"Cross", "Choose"}, {"Circle", "Back"}}, 32);
}

}  // namespace app
