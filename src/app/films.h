// Films that are files: on a USB disk, or copied to the console. Their folders, the
// subtitles beside them, and where each was left. Platform independent.
#pragma once

#include <cstdint>
#include <functional>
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
    // The roots that are there, or folders and films in the order people expect.
    const std::vector<Line>& lines() const { return lines_; }
    int focus() const { return focus_; }  // after leave(): the folder one came from
    std::string where() const;  // the open folder for people, "" at the roots
    const std::string& trouble() const { return trouble_; }

    // With the subtitles beside it, whose files are looked into for their language.
    stremio::Stream stream(const Line& film) const;

    // Writes at most every half a minute, unless `now`.
    void at(const std::string& path, uint64_t ms, uint64_t length_ms, bool now);

private:
    struct Place {
        std::string film;  // see key()
        uint64_t ms = 0, length_ms = 0;
    };
    // Where it is on its disk, and its size: films in two folders may have the same name.
    // Not the path of the disk itself, which depends on where it was put in.
    std::string key(const std::string& path, uint64_t size) const;
    void save(bool wait);

    const std::vector<Root> roots_;
    const std::string places_path_;
    const Log log_;
    std::string roots_told_;
    std::vector<std::string> open_;  // paths, the root first
    std::vector<Line> lines_;
    std::vector<Line> texts_;  // the subtitle files of the open folder
    int focus_ = 0;
    std::string trouble_;
    std::vector<Place> places_;  // the last one is the newest
    uint64_t saved_ms_ = 0;
    platform::Thread writer_;  // a slow disk must not hold up the pictures
};

// "Film 2" before "Film 10", whatever the case of the letters.
bool comes_before(const std::string& a, const std::string& b);

}  // namespace app
