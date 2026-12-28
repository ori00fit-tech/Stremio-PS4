#include "stremio/release.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "nlohmann/json.hpp"

namespace stremio {
namespace {
using Words = std::vector<std::string>;

Words words_of(const std::string& text) {
    Words out(1);
    for (const char c : text) {
        if (std::isalnum(static_cast<unsigned char>(c)) || (c & 0x80)) out.back() += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        else if (!out.back().empty()) out.emplace_back();
    }
    if (out.back().empty()) out.pop_back();
    return out;
}

bool has(const Words& words, const char* word) { return std::find(words.begin(), words.end(), word) != words.end(); }
bool has_pair(const Words& words, const char* a, const char* b) {
    for (size_t i = 0; i + 1 < words.size(); ++i)
        if (words[i] == a && words[i + 1] == b) return true;
    return false;
}

enum class Kind { Unknown, Disc, Web, Tv, Dvd, Cinema };
Kind kind_of(const Words& w) {
    for (const char* n : {"cam", "hdcam", "camrip", "hdts", "telesync", "ts", "tc"}) if (has(w, n)) return Kind::Cinema;
    for (const char* n : {"bluray", "bdrip", "brrip", "bdremux", "bd", "bdmux", "uhd"}) if (has(w, n)) return Kind::Disc;
    if (has_pair(w, "blu", "ray")) return Kind::Disc;
    for (const char* n : {"web", "webrip", "webdl", "amzn", "nf", "dsnp", "hmax", "atvp", "hulu", "webhd"}) if (has(w, n)) return Kind::Web;
    for (const char* n : {"hdtv", "pdtv", "tvrip", "dsr"}) if (has(w, n)) return Kind::Tv;
    for (const char* n : {"dvdrip", "dvd", "dvdscr", "dvd5", "dvd9"}) if (has(w, n)) return Kind::Dvd;
    return Kind::Unknown;
}

// "S01E11", "1x11": 1011; 0 when nothing says it.
int episode_of(const Words& words) {
    const auto number = [](const std::string& s, size_t& at) {
        int value = -1;
        for (int digits = 0; at < s.size() && digits < 3 && std::isdigit(static_cast<unsigned char>(s[at])); ++at, ++digits) value = std::max(value, 0) * 10 + (s[at] - '0');
        return value;
    };
    int season_alone = -1;
    for (const std::string& w : words) {
        size_t at = w[0] == 's' ? 1 : 0;
        const int season = number(w, at);
        if (season >= 0 && at < w.size() && w[at] == (w[0] == 's' ? 'e' : 'x')) {
            const int episode = number(w, ++at);
            if (episode > 0 && at == w.size()) return season * 1000 + episode;
        }
        // "S01 E11"
        if (w[0] == 'e' && season_alone >= 0) {
            at = 1;
            const int episode = number(w, at);
            if (episode > 0 && at == w.size()) return season_alone * 1000 + episode;
        }
        at = 1;
        season_alone = w[0] == 's' && w.size() > 1 ? number(w, at) : -1;
        if (at != w.size()) season_alone = -1;
    }
    return 0;
}

double stated_fps(const std::string& text) {
    const size_t open = text.rfind('(');
    if (open == std::string::npos || text.back() != ')') return 0;
    char* end = nullptr;
    const double fps = std::strtod(text.c_str() + open + 1, &end);
    return end == text.c_str() + text.size() - 1 && fps > 10 && fps < 100 ? fps : 0;
}

// The one who made a release stands at its end: "...x264-NAME", or first: "[NAME] ...".
std::string group_of(const std::string& text) {
    std::string name = text.substr(0, text.rfind(" ("));
    for (const char* end : {".srt", ".ass", ".ssa", ".sub", ".ar", ".ara", ".en"})
        if (const size_t n = std::string(end).size(); name.size() > n && name.compare(name.size() - n, n, end) == 0) name.resize(name.size() - n);
    size_t from = 0, to = std::string::npos;
    if (!name.empty() && name[0] == '[') from = 1, to = name.find(']');
    else if (const size_t dash = name.rfind('-'); dash != std::string::npos) from = dash + 1, to = name.size();
    if (to == std::string::npos || to <= from) return "";
    const Words w = words_of(name.substr(from, to - from));
    const std::string group = w.size() == 1 ? w[0] : "";
    // What follows the last dash of "WEB-DL" or of a title is nobody.
    return group.size() < 3 || group == "rip" || group == "ray" || std::all_of(group.begin(), group.end(), [](unsigned char c) { return std::isdigit(c); }) ? "" : group;
}
}  // namespace

int release_match(const std::string& film, const std::string& release, double fps) {
    const Words a = words_of(film), b = words_of(release);
    const int episode_a = episode_of(a), episode_b = episode_of(b);
    if (episode_a && episode_b && episode_a != episode_b) return kWrongEpisode;
    int score = 0;
    const Kind kind_a = kind_of(a), kind_b = kind_of(b);
    if (kind_a != Kind::Unknown && kind_b != Kind::Unknown) score += kind_a == kind_b ? 30 : -30;
    if (const std::string group = group_of(release); !group.empty() && has(a, group.c_str())) score += 25;
    // Other scenes, other times.
    for (const char* n : {"extended", "unrated", "uncut", "theatrical", "remastered", "imax", "redux"})
        if (has(a, n) != has(b, n)) score -= has(a, n) && kind_b == Kind::Unknown ? 5 : 25;
        else if (has(a, n)) score += 10;
    for (const char* n : {"amzn", "nf", "dsnp", "hmax", "atvp", "hulu", "repack", "proper"})
        if (has(a, n) && has(b, n)) score += 8;
    for (const char* n : {"2160p", "1080p", "720p", "480p"})
        if (has(a, n) && has(b, n)) score += 3;
    if (const double other = stated_fps(release); other > 0 && fps > 0) score += std::fabs(other / fps - 1) < 0.002 ? 8 : -15;
    return score;
}

std::string with_release_names(const std::string& answer) {
    using Json = nlohmann::json;
    Json json = Json::parse(answer, nullptr, false);
    if (!json.is_object()) return answer;
    const auto files = json.find("subtitles");
    if (files == json.end() || !files->is_array()) return answer;
    const auto text = [](const Json& of, const char* name) {
        const auto at = of.find(name);
        return at != of.end() && at->is_string() ? at->get<std::string>() : std::string();
    };
    bool changed = false;
    for (Json& f : *files) {
        if (!f.is_object() || !text(f, "label").empty()) continue;
        std::string name = text(f, "movieReleaseName");
        if (name.empty()) name = text(f, "subtitleFileName");
        if (name.empty() || name.size() > 300) continue;
        for (char& c : name)
            if (static_cast<unsigned char>(c) < ' ') c = ' ';
        if (const auto at = f.find("fpsMilli"); at != f.end() && at->is_number_integer()) {
            const int64_t milli = at->get<int64_t>();
            char fps[24];
            std::snprintf(fps, sizeof fps, " (%.3f)", static_cast<double>(milli) / 1000);
            if (milli > 10000 && milli < 100000) name += fps;
        }
        f["label"] = name;
        changed = true;
    }
    return changed ? json.dump(-1, ' ', false, Json::error_handler_t::replace) : answer;
}

}  // namespace stremio
