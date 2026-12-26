// What stremio-core tells the screens, see core/src/view.rs.
#pragma once

#include <cstdint>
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
};

constexpr char kContinue[] = "continue";  // Row::type of the unfinished titles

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

struct Video {
    std::string id, title, released;
    int season = 0, episode = 0;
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

struct Stream {
    std::string addon, name, description;
    std::string url;     // empty: we cannot play it, because of
    std::string reason;
    std::vector<Subtitles> subtitles;
    bool last = false;   // played last time
};

struct Details {
    std::string id, type, video;  // `video`: whose streams are listed
    bool meta_loading = false, streams_loading = false;
    std::string meta_error;
    std::string name, year, runtime, rating, description, poster, background;
    std::vector<std::string> genres;
    std::vector<Video> videos;  // specials (season 0) last
    std::vector<Stream> streams;  // the playable ones first
    std::vector<std::string> streams_failed;  // add-ons that did not answer
    uint64_t resume_ms = 0;  // where `video` was left, 0: nowhere
};

// False when `json` is not what core/src/view.rs writes.
bool parse(const std::string& json, Catalogs& out);
bool parse(const std::string& json, Details& out);
bool parse(const std::string& json, AddonSubtitles& out);

}  // namespace stremio
