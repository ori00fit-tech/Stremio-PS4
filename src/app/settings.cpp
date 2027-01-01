#include "app/settings.h"

#include <algorithm>

#include "app/sound_menu.h"
#include "nlohmann/json.hpp"
#include "platform/files.h"

namespace app {
using Json = nlohmann::json;
namespace {
constexpr size_t kMostSounds = 100, kMostSearches = 10, kLongestSearch = 200;
constexpr const char* kOrders[] = {"best", "smallest", "add-ons"};  // as in StreamOrder
}

std::string Settings::sound_of(const std::string& title) const {
    for (const auto& [id, language] : sounds)
        if (id == title) return language;
    return "";
}

void Settings::keep_sound(const std::string& title, const std::string& language) {
    if (title.empty() || language.empty()) return;
    sounds.erase(std::remove_if(sounds.begin(), sounds.end(), [&](const auto& s) { return s.first == title; }), sounds.end());
    sounds.emplace_back(title, language);
    if (sounds.size() > kMostSounds) sounds.erase(sounds.begin());
}

void Settings::keep_search(const std::string& query) {
    if (query.empty() || query.size() > kLongestSearch) return;
    searches.erase(std::remove(searches.begin(), searches.end(), query), searches.end());
    searches.insert(searches.begin(), query);
    if (searches.size() > kMostSearches) searches.pop_back();
}

int next_subtitle_size(int now, int step) {
    constexpr int kStep = 15;
    const int next = now + step * kStep;
    return next > kLargestSubtitles ? kSmallestSubtitles : next < kSmallestSubtitles ? kLargestSubtitles : next;
}

int line_after(int before_kb, double bytes_a_second) {
    return std::max(static_cast<int>(std::min(bytes_a_second / 1000, 1e6)), before_kb * 4 / 5);
}

Settings load_settings(const std::string& path) {
    Settings s;
    std::string text;
    if (path.empty() || !platform::read_file(path, text)) return s;
    const Json json = Json::parse(text, nullptr, false);
    if (!json.is_object()) return s;
    if (const auto at = json.find("language"); at != json.end() && at->is_string() && (*at == "en" || *at == "ar")) s.language = at->get<std::string>();
    if (const auto at = json.find("subtitles"); at != json.end() && at->is_string()) s.subtitles = at->get<std::string>();
    if (const auto at = json.find("sound"); at != json.end() && at->is_string()) s.sound = at->get<std::string>();
    if (const auto at = json.find("server"); at != json.end() && at->is_string()) s.server = at->get<std::string>();
    if (const auto at = json.find("subtitle_size"); at != json.end() && at->is_number_integer())
        s.subtitle_size = static_cast<int>(std::clamp<int64_t>(at->get<int64_t>(), kSmallestSubtitles, kLargestSubtitles));
    if (const auto at = json.find("subtitle_yellow"); at != json.end() && at->is_boolean()) s.subtitle_yellow = at->get<bool>();
    if (const auto at = json.find("subtitle_box"); at != json.end() && at->is_boolean()) s.subtitle_box = at->get<bool>();
    if (const auto at = json.find("next_episode"); at != json.end() && at->is_boolean()) s.next_episode = at->get<bool>();
    if (const auto at = json.find("change_source"); at != json.end() && at->is_boolean()) s.change_source = at->get<bool>();
    if (const auto at = json.find("translate"); at != json.end() && at->is_boolean()) s.translate = at->get<bool>();
    if (const auto at = json.find("motion"); at != json.end() && at->is_boolean()) s.motion = at->get<bool>();
    if (const auto at = json.find("torrents"); at != json.end() && at->is_boolean()) s.torrents = at->get<bool>();
    if (const auto at = json.find("sound_delay"); at != json.end() && at->is_number_integer())
        s.sound_delay = static_cast<int>(std::clamp<int64_t>(at->get<int64_t>(), -SoundMenu::kMostDelay, SoundMenu::kMostDelay));
    if (const auto at = json.find("line_kb"); at != json.end() && at->is_number_integer())
        s.line_kb = static_cast<int>(std::clamp<int64_t>(at->get<int64_t>(), 0, 1000000));
    if (const auto at = json.find("quality"); at != json.end() && at->is_number_integer())
        for (const int height : stremio::kWishes)
            if (*at == height) s.quality = height;
    if (const auto at = json.find("streams"); at != json.end() && at->is_string())
        for (int i = 0; i < 3; ++i)
            if (at->get<std::string>() == kOrders[i]) s.streams = static_cast<stremio::StreamOrder>(i);
    if (const auto at = json.find("sounds"); at != json.end() && at->is_array())
        for (const auto& one : *at)
            if (one.is_array() && one.size() == 2 && one[0].is_string() && one[1].is_string()) s.keep_sound(one[0].get<std::string>(), one[1].get<std::string>());
    if (const auto at = json.find("searches"); at != json.end() && at->is_array())
        for (auto one = at->rbegin(); one != at->rend(); ++one)
            if (one->is_string()) s.keep_search(one->get<std::string>());
    return s;
}

bool save_settings(const std::string& path, const Settings& s) {
    if (path.empty()) return false;
    const Json json = {{"language", s.language}, {"subtitles", s.subtitles}, {"subtitle_size", s.subtitle_size}, {"subtitle_yellow", s.subtitle_yellow}, {"subtitle_box", s.subtitle_box}, {"sound", s.sound}, {"next_episode", s.next_episode}, {"change_source", s.change_source}, {"translate", s.translate},
                       {"sound_delay", s.sound_delay}, {"streams", kOrders[static_cast<int>(s.streams)]}, {"quality", s.quality}, {"torrents", s.torrents}, {"motion", s.motion}, {"line_kb", s.line_kb}, {"server", s.server}, {"sounds", s.sounds}, {"searches", s.searches}};
    return platform::replace_file(path, json.dump(-1, ' ', false, Json::error_handler_t::replace));
}

namespace {
// Only what may stand in a header, however it was typed.
std::string clean_key(const std::string& text) {
    std::string key;
    for (const char c : text)
        if (c > ' ' && c < 0x7F) key += c;
    return key.size() > 256 ? "" : key;
}
}  // namespace

KeptSettings::KeptSettings(std::string file, std::string key_file) : path(std::move(file)), now(load_settings(path)), key_path_(std::move(key_file)) {
    std::string text;
    if (!key_path_.empty() && platform::file_size(key_path_) < 1024 && platform::read_file(key_path_, text)) key_ = clean_key(text);
}

bool KeptSettings::keep_translation_key(const std::string& typed) {
    key_ = clean_key(typed);
    if (key_path_.empty()) return false;
    if (!key_.empty()) return platform::replace_file(key_path_, key_, true);
    platform::remove_file(key_path_);
    return true;
}

}  // namespace app
