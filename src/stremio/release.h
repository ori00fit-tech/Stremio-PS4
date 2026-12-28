// Which subtitles were made for the release that is played: only those have its timing.
#pragma once

#include <string>

namespace stremio {

// How well subtitles for `release` fit the film `film`, both as release names, with other
// text around them. Higher is better, 0: nothing says it, below 0: they are for another
// one. `fps` is that of the film, 0: not known; `release` may end in "(23.976)".
int release_match(const std::string& film, const std::string& release, double fps);
constexpr int kWrongEpisode = -1000;
constexpr int kSameRelease = 50;  // the kind and those who made it

// The answer of an add-on for subtitles, where each file without a label gets the name of
// its release, and its pictures a second, as one. stremio-core leaves these out.
std::string with_release_names(const std::string& answer);

}  // namespace stremio
