// Text subtitles: separate SRT, WebVTT and ASS files, and the text packets inside MKV and
// MP4. Platform independent.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "player/pgs.h"

namespace player {

struct Cue {
    int64_t start_us = 0, end_us = 0;
    std::string text;  // UTF-8, lines separated by \n, no markup
    bool top = false;  // at the top of the screen
    std::shared_ptr<const SubtitlePicture> picture;  // instead of the text
    bool ends_pictures = false;                      // those before it, even when it has none itself
};

// A subtitle file whose language nothing says: UTF-8, or an old one for Windows.
bool looks_arabic(const std::string& file);

// Reads a whole SRT, WebVTT or ASS file, in the order of the start times. Bytes that are
// neither UTF-8 nor UTF-16 are taken as Windows-1252, or as Windows-1256 for languages in Arabic
// script. Broken entries are left out.
std::vector<Cue> parse_subtitles(const std::string& file, bool arabic = false);

// Removes <i>, {\an8} and the like, and blank lines.
std::string plain_text(const std::string& marked);
// Text and place of an entry of SRT.
void read_text(const std::string& marked, Cue& cue);
// What the header of an ASS track says about places.
struct AssStyles {
    int height = 288;                  // the screen that \pos counts in
    std::map<std::string, bool> top;   // styles at the top
};
AssStyles parse_ass_header(const std::string& header);
// Text and place of an event inside MKV: ReadOrder,Layer,Style,...,Text.
void read_ass(const std::string& event, const AssStyles& styles, Cue& cue);

// Adds one that was just read; the oldest go when there are too many.
void add_cue(std::vector<Cue>& cues, Cue cue);
// Everything to be shown at `time_us`, one line under the other: at the top, or below.
std::string text_at(const std::vector<Cue>& cues, int64_t time_us, bool top = false);
std::shared_ptr<const SubtitlePicture> picture_at(const std::vector<Cue>& cues, int64_t time_us);

}  // namespace player
