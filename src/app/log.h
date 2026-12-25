// Log to a file on the console and to the kernel log. Main thread only.
#pragma once

#include <string>

namespace app {

void log_open();
// Path of the log file, or a note when no location is writable.
const std::string& log_path();
void logf(const char* format, ...) __attribute__((format(printf, 1, 2)));
// Raw bytes of a structure filled by a system library.
void log_hex(const char* label, const void* data, size_t size);

}  // namespace app
