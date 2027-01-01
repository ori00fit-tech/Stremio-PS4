// What stremio-core tells the screens, see core/src/view.rs.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace stremio {

enum class Progress { Waiting, Loading, Ready, Failed };

struct Item {
    std::string id, type, name, year, poster;
    // Only of titles that were played:
    std::string note;   // shown instead of the year
    std::string video;  // the episode to go on with
    int progress = 0;   // percent
    bool saved = false;  // in the library
    // Only of titles that an add-on lists:
    std::string background = {}, runtime = {}, rating = {}, description = {};
    std::vector<std::string> genres = {};
    std::vector<std::string> countries = {};  // only in Discover
    std::string logo = {};  // its name as a picture
};

// The wide picture of a title, "" when it has none.
std::string wide_picture(const Item& item);
std::string logo_picture(const Item& item);  // the same for its name as a picture

struct Details;
struct Catalogs;
// Titles of these lists that share the most genres with it, at least two if it has two.
std::vector<Item> similar_titles(const Details& to, const Catalogs& lists, size_t most);

constexpr char kContinue[] = "continue";  // Row::type of the unfinished titles
constexpr char kForYou[] = "for you";     // and of what is like those played; `addon` has the genres, a line each
constexpr char kGenres[] = "genres";     // kinds of films; an item has its name, and the type and pictures of a title of that kind

struct Row {
    int index = 0;  // for load_board_rows()
    std::string title, type, addon, error;
    Progress progress = Progress::Waiting;
    std::vector<Item> items;
};

struct Catalogs {
    std::string query;  // of a search
    std::vector<Row> rows;
};

// A look through the lists of the add-ons, see core/src/discover.rs. "" is no wish.
struct Wish {
    std::string type, list, genre, year;
    std::map<std::string, std::string> others;  // what else the add-on lets one choose
};
struct Discover {
    struct List {
        std::string key, title, addon;
    };
    struct Other {
        std::string name, value;
        std::vector<std::string> options;
        bool required = false;
    };
    std::vector<std::string> types, genres, years;  // to choose from
    std::vector<List> lists;
    std::vector<Other> others;
    std::string type, list, genre, year;  // chosen
    bool genre_asked = false, year_asked = false;  // the add-on has done it, not only heard of it
    Progress progress = Progress::Loading;
    std::string error;
    bool more = false;  // pages
    std::vector<Item> items;
};

struct Video {
    std::string id, title, released;
    int season = 0, episode = 0;
    bool watched = false;
    std::string overview = {}, thumbnail = {};
};

struct Subtitles {
    std::string language, url;
    std::string addon, label;  // "" when they come with the stream
};

// What the add-ons have for the film that is being played.
struct AddonSubtitles {
    std::string url;  // of the film
    bool loading = false;
    std::vector<Subtitles> files;
};

// In which languages they have subtitles for a film or an episode that is only looked at.
struct Languages {
    std::string video;
    bool loading = false;
    bool failed = false;  // one of them did not answer: there may be more
    std::map<std::string, int> found;  // how many, by the code of the language
};

struct Stream {
    std::string addon, name, description;
    std::string url;     // empty: we cannot play it, because of
    std::string reason;
    std::vector<Subtitles> subtitles;
    bool last = false;   // played last time
    std::string group;   // the same in every episode of one release
    int height = 0;      // of the picture: 2160, 1080, 720... 0 when nothing says it
    uint64_t size = 0;   // bytes, 0 when nothing says it
    int sharing = -1;    // how many have the torrent, -1 when nothing says it
    std::string codec = {};  // of the video, when it is one the console cannot play: "AV1", "VP9", "H.264 10-bit"
    std::string format = {};  // "HEVC", "H.264", "" when nothing says it
    std::string flaw = {};  // why it is not worth suggesting although it plays, for people
    bool server = false; // it comes from the streaming server of the user
    bool local = false;    // a file: `url` and those of the subtitles are paths
    bool torrent = false;  // this console gets it from others: `url` is for torrent/link.h
};

constexpr int kMostHeight = 1080;  // the console's decoder takes no more

// Looks for them in the name and the description, which are free text.
int stated_height(const std::string& text);
uint64_t stated_size(const std::string& text);
int stated_sharing(const std::string& text);  // -1: nothing says it
std::string stated_wrong_codec(const std::string& text);  // empty: nothing says it
constexpr int kFewSharing = 5;  // less than this is likely to stop

std::string stated_format(const std::string& text, bool* ten_bits = nullptr);  // as Stream::format
std::string stated_flaw(const std::string& text);  // as Stream::flaw
int stated_minutes(const std::string& runtime);  // "24 min", "1h 32min"; 0: not understood

// Megabits a second, from size and length. 0 when one of them is not known, or when they
// do not fit each other: the size is that of a whole season then.
double needed_rate(const Stream& stream, int minutes);

// An add-on and the way its films come: one add-on can have good links and poor torrents.
std::string source_of(const Stream& stream);

// What films that were played before have shown, in megabits a second; 0: nothing.
struct Lessons {
    double smooth = 0;  // the most that played well
    double rough = 0;   // from here on films stopped again and again
    std::vector<std::string> poor;  // source_of() those that mostly did not start
};

constexpr int kWishes[] = {0, 1080, 720, 480};  // the heights to choose from
// 0: a picture of `height` is what was wished for. Else the next smaller ones are nearer than
// the larger ones, which need more of the line; what is hardly a picture any more is last.
int away_from(int wish, int height);

// The one to begin with, -1 when too little is known. Only by rules, in this order: the one
// of last time; what the line can carry; not one of a poor source; the larger picture; no torrent; more who share it;
// the smaller file. `line` is what torrents brought before, in bytes a second, 0: not known.
// `tried` are addresses that are not wanted again. `wish` is the height the user prefers, 0 for
// none: it comes after what the line is known not to carry and after poor sources, see
// away_from().
int suggested(const std::vector<Stream>& streams, int minutes, double line, const std::vector<std::string>& tried = {},
              const Lessons& lessons = {}, int wish = 0);

enum class StreamOrder { Best, Smallest, AsListed };
// Those that cannot be played come last, and just before them the pictures that are too
// large or in a codec the console does not know, or torrents that hardly anybody shares. What does not say how good or large it is follows those that do. Otherwise the
// order of the add-ons stays.
// With a `wish` the best are those nearest to it.
void order_streams(std::vector<Stream>& streams, StreamOrder order, int wish = 0);

struct Details {
    std::string id, type, video;  // `video`: whose streams are listed
    bool meta_loading = false, streams_loading = false;
    std::string meta_error;
    std::string name, year, runtime, rating, description, poster, background, logo;
    std::vector<std::string> genres, cast, countries;
    std::vector<Video> videos;  // specials (season 0) last
    std::vector<Stream> streams;  // the playable ones first
    std::vector<std::string> streams_failed;  // add-ons that did not answer
    bool saved = false;      // in the library
    uint64_t resume_ms = 0;  // where `video` was left, 0: nowhere
};

struct Addon {
    std::string url, name, version, description;
    std::vector<std::string> offers;  // "catalog", "stream"...
    bool is_protected = false;        // cannot be removed
    bool torrents = false;
};

struct Addons {
    std::vector<Addon> installed;
    bool standard_missing = false;  // one of those of a new console was removed
    bool locked = false;  // those of the account could not be read: no changes
};

// The answer to check_addon().
struct AddonPage {
    bool loading = false, needs_configuration = false, installed = false;
    std::string error;
    bool found = false;
    Addon addon;  // when it was found
};

struct Account {
    std::string user;  // "" when nobody is signed in; only a part of the address
    int saved = 0;     // titles in the library
    // To sign in: `code` is confirmed at `address`, `picture` leads there too.
    std::string code, address, picture;
    bool asking = false, signing_in = false, syncing = false;
    std::string error;
};

// Stremio's own program on a computer of the user: it turns torrents into films.
struct Server {
    enum class State { None, Checking, Ready, Failed } state = State::None;
    std::string address, version, error;
};
// What it says about a torrent. `address` is that of the film.
struct ServerStats {
    uint32_t peers = 0;
    double bytes_a_second = 0;
};
std::string stats_address(const std::string& address);
bool parse(const std::string& json, ServerStats& out);
std::string stats_text(const ServerStats& stats);

// False when `json` is not what core/src/view.rs writes.
bool parse(const std::string& json, Catalogs& out);
bool parse(const std::string& json, Discover& out);
bool parse(const std::string& json, Details& out);
bool parse(const std::string& json, AddonSubtitles& out);
bool parse(const std::string& json, Languages& out);
bool parse(const std::string& json, Addons& out);
bool parse(const std::string& json, AddonPage& out);
bool parse(const std::string& json, Account& out);
bool parse(const std::string& json, Server& out);

}  // namespace stremio
