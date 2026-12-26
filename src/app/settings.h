// What the user chose once and wants again. Platform independent.
#pragma once

#include <string>

namespace app {

constexpr int kSmallestSubtitles = 70, kLargestSubtitles = 160;  // percent

struct Settings {
    std::string subtitles;     // name of the language, "": none
    int subtitle_size = 100;   // percent
};

// What is missing or makes no sense is as in a new Settings.
Settings load_settings(const std::string& path);
bool save_settings(const std::string& path, const Settings& settings);

}  // namespace app
