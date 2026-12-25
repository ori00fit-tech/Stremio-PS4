// Checks whether libSceVideodec2, the alternative decoder, can be loaded.
#pragma once

#include <string>

namespace player {

// Loads the library, looks up its functions and returns one line for the
// screen; details go to the log. Creates no decoder, so "available" does not
// mean that decoding works. The library stays loaded.
std::string probe_videodec2();

}  // namespace player
