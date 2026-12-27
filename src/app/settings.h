// What the user chose once and wants again. Platform independent.
#pragma once

#include <string>

#include "stremio/content.h"

namespace app {

constexpr int kSmallestSubtitles = 70, kLargestSubtitles = 160;  // percent

// Steps through the sizes, and around at the ends.
int next_subtitle_size(int now, int step);

struct Settings {
    std::string subtitles;     // name of the language, "": none
    int subtitle_size = 100;   // percent
    std::string sound;         // name of the language, "": as in the film
    bool next_episode = true;  // plays by itself
    int sound_delay = 0;       // ms
    stremio::StreamOrder streams = stremio::StreamOrder::Best;
    // This console gets torrents itself. Only when the user wants it: the others see its
    // address on the internet.
    bool torrents = false;
    std::string server;  // address of the streaming server as it was typed, "": none
};

// What is missing or makes no sense is as in a new Settings.
Settings load_settings(const std::string& path);
bool save_settings(const std::string& path, const Settings& settings);

// The ones in use, shared by the screens, with their file.
struct KeptSettings {
    explicit KeptSettings(std::string file) : path(std::move(file)), now(load_settings(path)) {}
    bool save() const { return save_settings(path, now); }

    const std::string path;  // "" for none
    Settings now;
};

}  // namespace app
