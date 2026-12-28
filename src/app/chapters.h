// The parts of a film, as its file names them: to go from one to the next, and to leave out
// the opening. Nothing is guessed: files without chapters have none. Platform independent.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "player/demuxer.h"

namespace app {

class Chapters {
public:
    Chapters() = default;
    // In any order, also with nonsense among them.
    Chapters(std::vector<player::Chapter> all, uint64_t length_ms);

    bool empty() const { return all_.empty(); }
    // Where they begin, without the one at the beginning of the film.
    std::vector<uint64_t> marks() const;
    // "2/12: Name", "" for none.
    std::string name_at(uint64_t ms) const;
    // Where the next one begins, or this one; after its first seconds not the one before. -1: nowhere.
    int64_t next(uint64_t ms) const;
    int64_t previous(uint64_t ms) const;

    struct Skip {
        const char* what = "";  // "" for nothing: "Skip the opening"
        uint64_t from_ms = 0, to_ms = 0;
    };
    // What is worth leaving out at this moment.
    Skip skip_at(uint64_t ms) const;

private:
    struct Part {
        uint64_t from_ms, to_ms;
        std::string name;
    };
    int at(uint64_t ms) const;  // -1: before the first

    std::vector<Part> all_;  // by time
    uint64_t length_ms_ = 0;
};

}  // namespace app
