// Subtitles made for another release start too early or too late. Those in any language that
// were made for the played one show by how much: people keep the times when they translate.
// Platform independent.
#pragma once

#include <vector>

#include "player/subtitles.h"

namespace player {

struct Timing {
    bool compared = false;  // both had enough lines
    bool fits = false;      // the rest can be relied on
    double share = 0;       // of the lines that start together then
    double scale = 1;       // other pictures a second
    int64_t shift_us = 0;   // after that

    bool changes() const { return fits && (scale != 1 || shift_us > 250000 || shift_us < -250000); }
};

Timing compare_times(const std::vector<Cue>& cues, const std::vector<Cue>& reference);
void change_times(std::vector<Cue>& cues, const Timing& timing);

}  // namespace player
