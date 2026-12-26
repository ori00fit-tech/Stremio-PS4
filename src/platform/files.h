// Whole files, from any thread: musl's own files are not safe with the console's.
#pragma once

#include <string>

namespace platform {

// False when it does not exist or cannot be read.
bool read_file(const std::string& path, std::string& out);
// `secret`: only for the user the application runs as.
// `lasting`: returns only when it is on the disk.
bool write_file(const std::string& path, const std::string& data, bool secret = false, bool lasting = false);
// Replaces the file only once the new one is complete: the console may be switched
// off at any time.
bool replace_file(const std::string& path, const std::string& data, bool secret = false);
void remove_file(const std::string& path);
// Also true when it was there already.
bool make_folder(const std::string& path);

}  // namespace platform
