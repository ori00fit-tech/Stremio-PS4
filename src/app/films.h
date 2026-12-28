// Films that are files: on a USB disk, or copied to the console. Their folders, the
// subtitles beside them, and where each was left. Platform independent.
#pragma once

#include <cstdint>
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "platform/threads.h"
#include "stremio/content.h"

namespace app {

class Films {
public:
    struct Root { std::string path, name; };
    struct Line {
        std::string name, path;
        bool folder = false;
        bool search = false;  // not a film: leads to search()
        bool seen = false;
        std::string note = {};  // the folder of a film that is not listed there
        uint64_t size = 0;
        uint64_t left_ms = 0, length_ms = 0;  // 0: not begun, or seen to its end
    };

    using Log = std::function<void(const std::string&)>;
    // `places`: the file that remembers, "" for none.
    Films(std::vector<Root> roots, std::string places, Log log = {});

    // Looks again at the folder that is open. When it is gone, at the roots.
    void refresh();
    void enter(const Line& folder);
    bool leave();  // to the folder above; false at the roots
    // Films of all roots with these words in their name or that of their folder, "" for
    // all. It takes a while: update() is true when they are there.
    void search(const std::string& words);
    bool searching() const { return walk_ != nullptr; }
    bool update();
    // Opens the folder of a film. focus() is the film then.
    bool show(const std::string& film);
    // The films that were left lately, the roots that are there and the search, or folders and films in the order people expect.
    const std::vector<Line>& lines() const { return lines_; }
    int focus() const { return focus_; }  // after leave(): the folder one came from
    std::string where() const;  // the open folder or the search for people, "" at the roots
    bool in_folder() const { return !open_.empty(); }
    bool at_roots() const { return open_.empty() && !found_; }
    const std::string& trouble() const { return trouble_; }

    // With the subtitles beside it, whose files are looked into for their language.
    stremio::Stream stream(const Line& film) const;

    // Writes at most every half a minute, unless `now`.
    void at(const std::string& path, uint64_t ms, uint64_t length_ms, bool now);

private:
    struct Walk {  // through all folders
        ~Walk() { cancelled = true; }
        std::atomic<bool> cancelled{false}, done{false};
        std::vector<Line> found;
        unsigned folders = 0;
        bool more = false;
        platform::Thread thread;  // last: it ends before the others go
    };
    static void go(Walk& walk, const std::vector<std::string>& roots, const std::vector<std::string>& words);
    struct Place {
        std::string film;  // see key(). Seen: `ms` is the length
        uint64_t ms = 0, length_ms = 0;
    };
    // Where it is on its disk, and its size: films in two folders may have the same name.
    // Not the path of the disk itself, which depends on where it was put in.
    std::string key(const std::string& path, uint64_t size) const;
    const Root* root_of(const std::string& path) const;
    std::string folder_of(const std::string& path) const;  // for people
    void recall(Line& film) const;
    void list_unfinished();
    void save(bool wait);

    const std::vector<Root> roots_;
    const std::string places_path_;
    const Log log_;
    std::string roots_told_;
    std::vector<std::string> open_;  // paths, the root first
    std::vector<Line> lines_;
    int focus_ = 0;
    std::string trouble_;
    std::vector<Place> places_;  // the last one is the newest
    bool found_ = false;  // the lines are those of a search
    std::string words_;
    std::unique_ptr<Walk> walk_;
    uint64_t saved_ms_ = 0;
    platform::Thread writer_;  // a slow disk must not hold up the pictures
};

// "Film 2" before "Film 10", whatever the case of the letters.
bool comes_before(const std::string& a, const std::string& b);

}  // namespace app
