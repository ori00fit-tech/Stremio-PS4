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
constexpr size_t kMostPlaces = 500;
constexpr uint64_t kSaveEveryMs = 30000;
constexpr size_t kUnfinished = 3;  // shown above the disks
constexpr size_t kMostFound = 1000, kMostFolders = 5000, kDeepest = 12;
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
bool is_hidden(const std::string& name) { return name[0] == '.' || name[0] == '$' || name == "System Volume Information"; }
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

const Films::Root* Films::root_of(const std::string& path) const {
    const Root* best = nullptr;
    for (const Root& r : roots_)
        if (path.size() > r.path.size() && path.compare(0, r.path.size(), r.path) == 0 && path[r.path.size()] == '/' && (!best || r.path.size() > best->path.size())) best = &r;
    return best;
}

std::string Films::key(const std::string& path, uint64_t size) const {
    const Root* const root = root_of(path);
    return path.substr(root ? root->path.size() + 1 : 0) + "/" + std::to_string(size);
}

std::string Films::folder_of(const std::string& path) const {
    const Root* const root = root_of(path);
    if (!root) return "";
    std::string out = root->name;
    const size_t end = path.rfind('/');
    for (size_t at = root->path.size(); at < end;) {
        const size_t next = path.find('/', at + 1);
        out += " / " + path.substr(at + 1, next - at - 1);
        at = next;
    }
    return out;
}

void Films::recall(Line& film) const {
    const std::string own = key(film.path, film.size);
    for (const Place& p : places_) {
        if (p.film != own) continue;
        film.seen = p.ms >= p.length_ms;
        film.left_ms = film.seen ? 0 : p.ms;
        film.length_ms = film.seen ? 0 : p.length_ms;
    }
}

void Films::save(bool wait) {
    if (places_path_.empty()) return;
    Json json = Json::array();
    for (const Place& p : places_) json.push_back({{"film", p.film}, {"ms", p.ms}, {"length_ms", p.length_ms}});
    const auto write = [path = places_path_, text = json.dump(-1, ' ', false, Json::error_handler_t::replace)] { platform::replace_file(path, text, true); };
    writer_.join();
    if (wait || !writer_.start("places", 64 * 1024, write)) write();
}

void Films::list_unfinished() {
    size_t asked = 0;
    for (auto p = places_.rbegin(); p != places_.rend() && lines_.size() < kUnfinished && asked < 30; ++p) {
        if (p->ms >= p->length_ms) continue;
        ++asked;
        const size_t end = p->film.rfind('/');
        if (end == std::string::npos) continue;
        const std::string size = p->film.substr(end + 1);
        for (const Root& r : roots_) {
            Line line;
            line.path = r.path + "/" + p->film.substr(0, end);
            line.size = platform::file_size(line.path);
            if (line.size == 0 || std::to_string(line.size) != size) continue;
            line.name = base(line.path);
            line.note = folder_of(line.path);
            recall(line);
            lines_.push_back(std::move(line));
            break;
        }
    }
}

void Films::go(Walk& walk, const std::vector<std::string>& roots, const std::vector<std::string>& words) {
    struct Folder { std::string path; size_t root, depth; };
    std::vector<Folder> waiting;
    for (auto r = roots.rbegin(); r != roots.rend(); ++r) waiting.push_back({*r, r->size(), 0});
    std::vector<platform::Entry> entries;
    while (!waiting.empty() && !walk.cancelled) {
        const Folder folder = std::move(waiting.back());
        waiting.pop_back();
        if (++walk.folders > kMostFolders) {
            walk.more = true;
            break;
        }
        if (!platform::list_folder(folder.path, entries)) continue;
        for (const platform::Entry& e : entries) {
            if (walk.cancelled) return;
            if (is_hidden(e.name)) continue;
            Line line;
            line.name = e.name;
            line.path = folder.path + "/" + e.name;
            if (e.folder) {
                if (folder.depth < kDeepest) waiting.push_back({line.path, folder.root, folder.depth + 1});
                continue;
            }
            if (!is_film(e.name)) continue;
            const std::string all = low(line.path.substr(folder.root));
            if (!std::all_of(words.begin(), words.end(), [&](const std::string& w) { return all.find(w) != std::string::npos; })) continue;
            if (walk.found.size() >= kMostFound) {
                walk.more = true;
                return;
            }
            line.size = platform::file_size(line.path);
            walk.found.push_back(std::move(line));
        }
    }
}

void Films::search(const std::string& words) {
    open_.clear();
    walk_.reset();
    lines_.clear();
    trouble_.clear();
    focus_ = 0;
    found_ = true;
    words_ = words;
    std::vector<std::string> each, roots;
    for (size_t at = 0; (at = words.find_first_not_of(" \t\r\n", at)) != std::string::npos;) {
        const size_t end = std::min(words.find_first_of(" \t\r\n", at), words.size());
        each.push_back(low(words.substr(at, end - at)));
        at = end;
    }
    for (const Root& r : roots_) roots.push_back(r.path);
    walk_ = std::make_unique<Walk>();
    const auto work = [walk = walk_.get(), roots = std::move(roots), each = std::move(each)] {
        go(*walk, roots, each);
        walk->done = true;
    };
    if (!walk_->thread.start("films", 128 * 1024, work)) work();
}

bool Films::update() {
    if (!walk_ || !walk_->done) return false;
    const std::unique_ptr<Walk> walk = std::move(walk_);
    lines_ = std::move(walk->found);
    for (Line& l : lines_) {
        l.note = folder_of(l.path);
        recall(l);
    }
    std::sort(lines_.begin(), lines_.end(), [](const Line& a, const Line& b) { return a.name != b.name ? comes_before(a.name, b.name) : a.path < b.path; });
    if (walk->more) trouble_ = "There are more films than can be listed. Look for a word of the name.";
    if (log_) log_("films: a search went through " + std::to_string(walk->folders) + " folders and found " + std::to_string(lines_.size()) + (walk->more ? " films, not all" : " films"));
    return true;
}

bool Films::show(const std::string& film) {
    const Root* const root = root_of(film);
    if (!root) return false;
    walk_.reset();
    found_ = false;
    open_ = {root->path};
    for (size_t at = film.find('/', root->path.size() + 1); at != std::string::npos; at = film.find('/', at + 1)) open_.push_back(film.substr(0, at));
    refresh();
    for (size_t i = 0; i < lines_.size(); ++i)
        if (lines_[i].path == film) return focus_ = static_cast<int>(i), true;
    return false;
}

void Films::refresh() {
    if (found_) return search(std::string(words_));
    lines_.clear();
    trouble_.clear();
    focus_ = 0;
    std::vector<platform::Entry> found;
    if (!open_.empty() && !platform::list_folder(open_.back(), found)) {
        trouble_ = "This folder cannot be read. Is the disk still there?";
        open_.clear();
    }
    if (open_.empty()) {
        list_unfinished();
        const size_t films = lines_.size();
        std::string told;  // no names of films
        for (const Root& r : roots_) {
            int error = 0;
            char text[64];
            // The console may keep the folder of a disk that is not there.
            if (platform::list_folder(r.path, found, &error) && !found.empty()) {
                Line disk;
                disk.name = r.name, disk.path = r.path, disk.folder = true;
                lines_.push_back(std::move(disk));
            }
            std::snprintf(text, sizeof text, " %lu entries, 0x%08X;", static_cast<unsigned long>(found.size()), static_cast<unsigned>(error));
            told += " " + r.path + text;
        }
        if (lines_.size() > films) {
            Line look;
            look.name = "Search the films";
            look.search = true;
            lines_.push_back(std::move(look));
        }
        if (log_ && told != roots_told_) log_("films:" + told);
        roots_told_ = told;
        return;
    }
    size_t texts = 0;
    for (const platform::Entry& e : found) {
        if (is_hidden(e.name)) continue;
        Line line;
        line.name = e.name, line.path = open_.back() + "/" + e.name, line.folder = e.folder;
        texts += !e.folder && is_text(e.name);
        if (!e.folder && !is_film(e.name)) continue;
        if (!e.folder) {
            line.size = platform::file_size(line.path);
            recall(line);
        }
        lines_.push_back(std::move(line));
    }
    if (log_) {
        const auto folders = std::count_if(lines_.begin(), lines_.end(), [](const Line& l) { return l.folder; });
        const auto unread = std::count_if(lines_.begin(), lines_.end(), [](const Line& l) { return !l.folder && l.size == 0; });
        char text[128];
        std::snprintf(text, sizeof text, "films: a folder with %lu entries: %ld folders, %ld films, %ld of them cannot be read, %lu subtitle files", static_cast<unsigned long>(found.size()),
                      static_cast<long>(folders), static_cast<long>(lines_.size()) - static_cast<long>(folders), static_cast<long>(unread), static_cast<unsigned long>(texts));
        log_(text);
    }
    const auto order = [](const Line& a, const Line& b) { return a.folder != b.folder ? a.folder : comes_before(a.name, b.name); };
    std::sort(lines_.begin(), lines_.end(), order);
}

void Films::enter(const Line& folder) {
    if (!folder.folder) return;
    open_.push_back(std::string(folder.path));
    refresh();
}

bool Films::leave() {
    if (found_) {
        walk_.reset();
        found_ = false;
        refresh();
        for (size_t i = 0; i < lines_.size(); ++i)
            if (lines_[i].search) focus_ = static_cast<int>(i);
        return true;
    }
    if (open_.empty()) return false;
    const std::string from = open_.back();
    open_.pop_back();
    refresh();
    for (size_t i = 0; i < lines_.size(); ++i)
        if (lines_[i].path == from) focus_ = static_cast<int>(i);
    return true;
}

std::string Films::where() const {
    if (found_) return words_.empty() ? "All films" : words_;
    return open_.empty() ? "" : folder_of(open_.back() + "/");
}

stremio::Stream Films::stream(const Line& film) const {
    stremio::Stream s;
    s.name = film.name;
    s.url = film.path;
    s.local = true;
    s.size = film.size;
    const std::string name = low(film.name.substr(0, dot(film.name)));
    const std::string folder = film.path.substr(0, film.path.rfind('/'));
    std::vector<platform::Entry> entries;
    platform::list_folder(folder, entries);
    std::sort(entries.begin(), entries.end(), [](const platform::Entry& a, const platform::Entry& b) { return comes_before(a.name, b.name); });
    for (const platform::Entry& t : entries) {
        if (t.folder || is_hidden(t.name) || !is_text(t.name)) continue;
        const std::string path = folder + "/" + t.name;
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
        if (platform::file_size(path) <= kLargestText && platform::read_file(path, content) && player::looks_arabic(content)) {
            if (language != "fa" && language != "per" && language != "fas" && language != "ur" && language != "urd") language = "ar";
        }
        s.subtitles.push_back({language, path, "Beside the film", t.name});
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
    const bool was_seen = known && old->ms >= old->length_ms;
    if (known) places_.erase(old);
    // The names after a film are not worth going back to, nor is its first half minute.
    const bool seen = length_ms > 0 && ms >= length_ms / 100 * 95;
    const bool keep = !seen && ms > 30000 && length_ms > 0;
    if (keep) places_.push_back({film, ms, length_ms});
    else if (seen || was_seen) places_.push_back({film, 1, 1});
    if (places_.size() > kMostPlaces) places_.erase(places_.begin());
    shown->seen = !keep && (seen || was_seen);
    shown->left_ms = keep ? ms : 0;
    shown->length_ms = keep ? length_ms : 0;
    if (!keep && !seen && !known) return;
    const uint64_t since = ms > saved_ms_ ? ms - saved_ms_ : saved_ms_ - ms;
    if (!now && since < kSaveEveryMs) return;
    saved_ms_ = ms;
    save(now);
}

}  // namespace app
