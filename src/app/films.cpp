#include "app/films.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "nlohmann/json.hpp"
#include "platform/files.h"
#include "player/subtitles.h"

namespace app {
namespace {
using Json = nlohmann::json;
constexpr size_t kMostPlaces = 200;
constexpr uint64_t kSaveEveryMs = 30000;
constexpr size_t kLargestText = 8 * 1024 * 1024;

char low(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
std::string low(std::string s) {
    for (char& c : s) c = low(c);
    return s;
}
std::string base(const std::string& path) { return path.substr(path.rfind('/') + 1); }
size_t dot(const std::string& name) {
    const size_t at = name.rfind('.');
    return at == std::string::npos || at == 0 ? name.size() : at;
}
bool ends_as(const std::string& name, std::initializer_list<const char*> kinds) {
    const std::string end = low(name.substr(dot(name)));
    return std::any_of(kinds.begin(), kinds.end(), [&](const char* k) { return end == k; });
}
bool is_film(const std::string& name) {
    return ends_as(name, {".mkv", ".mp4", ".m4v", ".mov", ".ts", ".m2ts", ".mts"});
}
bool is_text(const std::string& name) { return ends_as(name, {".srt", ".vtt", ".ass", ".ssa"}); }
}  // namespace

bool comes_before(const std::string& a, const std::string& b) {
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    size_t i = 0, k = 0;
    while (i < a.size() && k < b.size()) {
        if (digit(a[i]) && digit(b[k])) {
            while (i < a.size() && a[i] == '0') ++i;
            while (k < b.size() && b[k] == '0') ++k;
            size_t end_a = i, end_b = k;
            while (end_a < a.size() && digit(a[end_a])) ++end_a;
            while (end_b < b.size() && digit(b[end_b])) ++end_b;
            if (end_a - i != end_b - k) return end_a - i < end_b - k;
            const int order = a.compare(i, end_a - i, b, k, end_b - k);
            if (order != 0) return order < 0;
            i = end_a, k = end_b;
            continue;
        }
        const auto x = static_cast<unsigned char>(low(a[i])), y = static_cast<unsigned char>(low(b[k]));
        if (x != y) return x < y;
        ++i, ++k;
    }
    if (a.size() - i != b.size() - k) return a.size() - i < b.size() - k;
    return a < b;  // the same but for case or zeros
}

Films::Films(std::vector<Root> roots, std::string places, Log log)
    : roots_(std::move(roots)), places_path_(std::move(places)), log_(std::move(log)) {
    std::string text;
    if (places_path_.empty() || !platform::read_file(places_path_, text)) return;
    const Json json = Json::parse(text, nullptr, false);
    if (!json.is_array()) return;
    for (const Json& p : json) {
        if (!p.is_object()) continue;
        const auto film = p.find("film"), ms = p.find("ms"), length = p.find("length_ms");
        if (film == p.end() || !film->is_string() || ms == p.end() || !ms->is_number_unsigned() || length == p.end() || !length->is_number_unsigned()) continue;
        if (places_.size() < kMostPlaces) places_.push_back({film->get<std::string>(), ms->get<uint64_t>(), length->get<uint64_t>()});
    }
}

std::string Films::key(const std::string& path, uint64_t size) const {
    const size_t disk = open_.empty() ? 0 : open_.front().size() + 1;
    return path.substr(std::min(disk, path.size())) + "/" + std::to_string(size);
}

void Films::save(bool wait) {
    if (places_path_.empty()) return;
    Json json = Json::array();
    for (const Place& p : places_) json.push_back({{"film", p.film}, {"ms", p.ms}, {"length_ms", p.length_ms}});
    const auto write = [path = places_path_, text = json.dump(-1, ' ', false, Json::error_handler_t::replace)] { platform::replace_file(path, text, true); };
    writer_.join();
    if (wait || !writer_.start("places", 64 * 1024, write)) write();
}

void Films::refresh() {
    lines_.clear();
    texts_.clear();
    trouble_.clear();
    focus_ = 0;
    std::vector<platform::Entry> found;
    if (!open_.empty() && !platform::list_folder(open_.back(), found)) {
        trouble_ = "This folder cannot be read. Is the disk still there?";
        open_.clear();
    }
    if (open_.empty()) {
        std::string told;  // no names of films
        for (const Root& r : roots_) {
            int error = 0;
            char text[64];
            // The console may keep the folder of a disk that is not there.
            if (platform::list_folder(r.path, found, &error) && !found.empty()) lines_.push_back({r.name, r.path, true, 0, 0, 0});
            std::snprintf(text, sizeof text, " %lu entries, 0x%08X;", static_cast<unsigned long>(found.size()), static_cast<unsigned>(error));
            told += " " + r.path + text;
        }
        if (log_ && told != roots_told_) log_("films:" + told);
        roots_told_ = told;
        return;
    }
    for (const platform::Entry& e : found) {
        if (e.name[0] == '.' || e.name[0] == '$' || e.name == "System Volume Information") continue;
        Line line{e.name, open_.back() + "/" + e.name, e.folder, 0, 0, 0};
        if (!e.folder && is_text(e.name)) texts_.push_back(line);
        if (!e.folder && !is_film(e.name)) continue;
        if (!e.folder) {
            line.size = platform::file_size(line.path);
            const std::string film = key(line.path, line.size);
            for (const Place& p : places_)
                if (p.film == film) line.left_ms = p.ms, line.length_ms = p.length_ms;
        }
        lines_.push_back(std::move(line));
    }
    if (log_) {
        const auto folders = std::count_if(lines_.begin(), lines_.end(), [](const Line& l) { return l.folder; });
        const auto unread = std::count_if(lines_.begin(), lines_.end(), [](const Line& l) { return !l.folder && l.size == 0; });
        char text[128];
        std::snprintf(text, sizeof text, "films: a folder with %lu entries: %ld folders, %ld films, %ld of them cannot be read, %lu subtitle files", static_cast<unsigned long>(found.size()),
                      static_cast<long>(folders), static_cast<long>(lines_.size()) - static_cast<long>(folders), static_cast<long>(unread), static_cast<unsigned long>(texts_.size()));
        log_(text);
    }
    const auto order = [](const Line& a, const Line& b) { return a.folder != b.folder ? a.folder : comes_before(a.name, b.name); };
    std::sort(lines_.begin(), lines_.end(), order);
    std::sort(texts_.begin(), texts_.end(), order);
}

void Films::enter(const Line& folder) {
    if (!folder.folder) return;
    open_.push_back(std::string(folder.path));
    refresh();
}

bool Films::leave() {
    if (open_.empty()) return false;
    const std::string from = open_.back();
    open_.pop_back();
    refresh();
    for (size_t i = 0; i < lines_.size(); ++i)
        if (lines_[i].path == from) focus_ = static_cast<int>(i);
    return true;
}

std::string Films::where() const {
    if (open_.empty()) return "";
    std::string out;
    for (const Root& r : roots_)
        if (r.path == open_.front()) out = r.name;
    for (size_t i = 1; i < open_.size(); ++i) out += " / " + base(open_[i]);
    return out;
}

stremio::Stream Films::stream(const Line& film) const {
    stremio::Stream s;
    s.name = film.name;
    s.url = film.path;
    s.local = true;
    s.size = film.size;
    const std::string name = low(film.name.substr(0, dot(film.name)));
    for (const Line& t : texts_) {
        // "Film.srt", "Film.ar.srt", "Film.Arabic.srt"
        const std::string text = low(t.name.substr(0, dot(t.name)));
        if (text.compare(0, name.size(), name) != 0) continue;
        std::string language;
        if (text.size() > name.size()) {
            if (text[name.size()] != '.' && text[name.size()] != '_') continue;
            language = text.substr(name.size() + 1);
        }
        if (language.find_first_of(". ") != std::string::npos) language.clear();
        std::string content;
        if (platform::file_size(t.path) <= kLargestText && platform::read_file(t.path, content) && player::looks_arabic(content)) {
            if (language != "fa" && language != "per" && language != "fas" && language != "ur" && language != "urd") language = "ar";
        }
        s.subtitles.push_back({language, t.path, "Beside the film", t.name});
    }
    return s;
}

void Films::at(const std::string& path, uint64_t ms, uint64_t length_ms, bool now) {
    uint64_t size = 0;
    Line* shown = nullptr;
    for (Line& l : lines_)
        if (l.path == path) shown = &l, size = l.size;
    if (!shown) return;
    const std::string film = key(path, size);
    const auto old = std::find_if(places_.begin(), places_.end(), [&](const Place& p) { return p.film == film; });
    const bool known = old != places_.end();
    if (known) places_.erase(old);
    // The names after a film are not worth going back to, nor is its first half minute.
    const bool keep = ms > 30000 && length_ms > 0 && ms < length_ms / 100 * 95;
    if (keep) places_.push_back({film, ms, length_ms});
    if (places_.size() > kMostPlaces) places_.erase(places_.begin());
    shown->left_ms = keep ? ms : 0;
    shown->length_ms = keep ? length_ms : 0;
    if (!keep && !known) return;
    const uint64_t since = ms > saved_ms_ ? ms - saved_ms_ : saved_ms_ - ms;
    if (!now && since < kSaveEveryMs) return;
    saved_ms_ = ms;
    save(now);
}

}  // namespace app
