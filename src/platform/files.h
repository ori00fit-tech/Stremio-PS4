// Whole files, from any thread: musl's own files are not safe with the console's.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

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

struct Entry {
    std::string name;
    bool folder = false;
};
// What is in a folder, in no order. False when there is none or it cannot be read; the
// number of the error is in `error` then. Stops at some thousands.
bool list_folder(const std::string& path, std::vector<Entry>& out, int* error = nullptr);
uint64_t file_size(const std::string& path);  // 0 when it cannot be read

}  // namespace platform
