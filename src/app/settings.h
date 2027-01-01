// What the user chose once and wants again. Platform independent.
#pragma once

#include <string>
#include <utility>
#include <vector>

#include "stremio/content.h"

namespace app {

constexpr int kSmallestSubtitles = 70, kLargestSubtitles = 160;  // percent

// Steps through the sizes, and around at the ends.
int next_subtitle_size(int now, int step);

struct Settings {
    std::string subtitles;     // name of the language, "": none
    int subtitle_size = 100;   // percent
    std::string sound;         // name of the language, "": the one the film was made in
    bool next_episode = true;  // plays by itself
    bool change_source = true;  // when the suggested one does not carry the film, without asking
    bool translate = true;     // English subtitles by machine, only when there are no Arabic ones
    int sound_delay = 0;       // ms
    stremio::StreamOrder streams = stremio::StreamOrder::Best;
    // This console gets torrents itself. Only when the user wants it: the others see its
    // address on the internet.
    bool torrents = false;
    int line_kb = 0;     // a second, what torrents brought lately, 0: not measured
    std::string server;  // address of the streaming server as it was typed, "": none
    bool motion = true;  // of the screens: gliding and fading
    std::string language;  // of the screens: "en", "ar" or "" for that of the console
    bool subtitle_yellow = false, subtitle_box = false;  // else white, with a dark edge
    int quality = 0;     // the height that is preferred, one of stremio::kWishes; 0: the best that works
    // The language of the sound that was picked while a title played: the next episode begins
    // with it. Identifier and language, the last one picked at the end.
    std::vector<std::pair<std::string, std::string>> sounds;

    // What was searched for, the last one first.
    std::vector<std::string> searches;
    void keep_search(const std::string& query);

    std::string sound_of(const std::string& title) const;  // "" when none was picked
    void keep_sound(const std::string& title, const std::string& language);
};

// After a film: a slow one alone does not say much about the line, several do.
int line_after(int before_kb, double bytes_a_second);

// What is missing or makes no sense is as in a new Settings.
Settings load_settings(const std::string& path);
bool save_settings(const std::string& path, const Settings& settings);

// The ones in use, shared by the screens, with their file.
struct KeptSettings {
    explicit KeptSettings(std::string file, std::string key_file = "");
    bool save() const { return save_settings(path, now); }

    const std::string path;  // "" for none
    Settings now;

    // Of the user, for the translation, or an email address for MyMemory, "": none. In a file of its own that can also be put
    // there from a computer; never among the settings nor in the log.
    const std::string& translation_key() const { return key_; }
    // False when it cannot be written. "" removes it.
    bool keep_translation_key(const std::string& typed);

private:
    const std::string key_path_;
    std::string key_;
};

}  // namespace app
