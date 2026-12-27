// A torrent as the address of a stream, the way core/src/server.rs writes it:
// "torrent:<info hash>/<number of the file, -1: not known>?tr=<tracker>&tr=..."
#pragma once

#include <string>

#include "torrent/torrent.h"

namespace torrent {

// Asked when a stream names no tracker: without one nobody can be found.
extern const std::vector<std::string> kPublicTrackers;

bool is_link(const std::string& address);
bool parse_link(const std::string& address, Source& out);

// How it goes, for people. `film_rate`: bytes a second that the film takes, 0: not known.
std::string status_text(const Stats& stats, double film_rate = 0);

}  // namespace torrent
