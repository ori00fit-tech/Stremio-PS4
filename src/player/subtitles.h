// Text subtitles: separate SRT and WebVTT files, and the text packets inside MKV and
// MP4. Platform independent.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace player {

struct Cue {
    int64_t start_us = 0, end_us = 0;
    std::string text;  // UTF-8, lines separated by \n, no markup
};

// Reads a whole SRT or WebVTT file, in the order of the start times. Bytes that are
// not UTF-8 are taken as Windows-1252, or as Windows-1256 for languages in Arabic
// script. Broken entries are left out.
std::vector<Cue> parse_subtitles(const std::string& file, bool arabic = false);

// Removes <i>, {\an8} and the like, and blank lines.
std::string plain_text(const std::string& marked);
// The text field of an event inside MKV: ReadOrder,Layer,Style,...,Text.
std::string ass_text(const std::string& event);

// Everything to be shown at `time_us`, one line under the other.
std::string text_at(const std::vector<Cue>& cues, int64_t time_us);

}  // namespace player
