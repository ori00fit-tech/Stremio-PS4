// Writes down where the app crashed; the console's own report is encrypted.
#pragma once

#include <string>

namespace app {

// Returns the report of the previous run, "" if it did not crash, and watches this
// one. scripts/symbolize.sh turns the addresses of a report into source lines.
std::string crash_watch();

}  // namespace app
