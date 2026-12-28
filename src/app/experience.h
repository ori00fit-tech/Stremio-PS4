// What became of the films that were played, for the suggestion of a source. Kept on the
// console only, without names of films. Platform independent.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "stremio/content.h"

namespace app {

// One film, as the player saw it.
struct Outcome {
    bool started = false;       // it showed a picture
    bool gave_up = false;       // it failed before that, or it was left for another source
    bool wrong = false;         // it is something much shorter than the film
    uint64_t position_ms = 0;   // where it was left
    double speed_mbit = 0;      // the most that arrived, 0: not measured
    uint64_t watched_s = 0;     // without pauses
    double mbit_a_second = 0;   // of the pictures, on average; 0: not measured
    uint32_t shown = 0, dropped = 0, stalls = 0;
};

class Experience {
public:
    explicit Experience(std::string path);  // "" for none
    void add(const stremio::Stream& stream, const Outcome& outcome);
    // What it means for the next choice.
    stremio::Lessons lessons() const;

private:
    struct Played {
        std::string source;  // see stremio::source_of()
        bool started = false;
        int kbit = 0;  // a second; 0: says nothing about the line and the console
        bool smooth = false;
    };
    const std::string path_;
    std::vector<Played> played_;  // the last one is the newest
};

}  // namespace app
