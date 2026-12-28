#include "app/taste.h"

#include <algorithm>
#include <set>

#include "nlohmann/json.hpp"
#include "platform/files.h"
#include "ui/utf8.h"

namespace app {
using Json = nlohmann::json;
namespace {
constexpr size_t kMost = 60, kMostText = 280;
constexpr size_t kOwn = 20;  // so many of the last titles say what somebody likes
constexpr size_t kGenres = 4;

std::string text(const Json& json, const char* key) {
    const auto at = json.find(key);
    return at != json.end() && at->is_string() ? at->get<std::string>() : "";
}

std::string beginning(const std::string& all) {
    size_t i = 0, space = 0;
    for (size_t n = 0; i < all.size() && n < kMostText; ++n) {
        if (all[i] == ' ') space = i;
        ui::next_codepoint(all, i);
    }
    return i >= all.size() ? all : all.substr(0, space > 0 ? space : i) + "...";
}
}  // namespace

Taste::Taste(std::string path) : path_(std::move(path)) {
    std::string file;
    if (path_.empty() || !platform::read_file(path_, file)) return;
    const Json json = Json::parse(file, nullptr, false);
    if (!json.is_array()) return;
    for (const Json& one : json) {
        if (!one.is_object() || known_.size() >= kMost) continue;
        stremio::Item item;
        item.id = text(one, "id");
        if (item.id.empty()) continue;
        item.year = text(one, "year"), item.runtime = text(one, "runtime"), item.rating = text(one, "rating");
        item.description = text(one, "description"), item.background = text(one, "background");
        if (const auto genres = one.find("genres"); genres != one.end() && genres->is_array())
            for (const Json& g : *genres)
                if (g.is_string()) item.genres.push_back(g.get<std::string>());
        known_.push_back(std::move(item));
    }
}

void Taste::save() const {
    if (path_.empty()) return;
    Json json = Json::array();
    for (const auto& i : known_)
        json.push_back({{"id", i.id}, {"year", i.year}, {"runtime", i.runtime}, {"rating", i.rating}, {"description", i.description}, {"background", i.background}, {"genres", i.genres}});
    platform::replace_file(path_, json.dump(-1, ' ', false, Json::error_handler_t::replace), true);
}

void Taste::played(const stremio::Details& title) {
    if (title.id.empty() || (title.genres.empty() && title.description.empty())) return;
    known_.erase(std::remove_if(known_.begin(), known_.end(), [&](const auto& i) { return i.id == title.id; }), known_.end());
    stremio::Item item;
    item.id = title.id, item.year = title.year, item.runtime = title.runtime, item.rating = title.rating;
    item.description = beginning(title.description), item.background = title.background, item.genres = title.genres;
    known_.push_back(std::move(item));
    if (known_.size() > kMost) known_.erase(known_.begin());
    save();
}

void Taste::forget(const std::string& id) {
    const auto gone = std::remove_if(known_.begin(), known_.end(), [&](const auto& i) { return i.id == id; });
    if (gone == known_.end()) return;
    known_.erase(gone, known_.end());
    save();
}

void Taste::clear() {
    known_.clear();
    if (!path_.empty()) platform::remove_file(path_);
}

void Taste::describe(stremio::Item& item) const {
    const auto at = std::find_if(known_.begin(), known_.end(), [&](const auto& i) { return i.id == item.id; });
    if (at == known_.end()) return;
    const auto fill = [](std::string& to, const std::string& from) {
        if (to.empty()) to = from;
    };
    fill(item.year, at->year), fill(item.runtime, at->runtime), fill(item.rating, at->rating);
    fill(item.description, at->description), fill(item.background, at->background);
    if (item.genres.empty()) item.genres = at->genres;
}

Taste::Suggestions Taste::suggest(const std::vector<stremio::Item>& own, const stremio::Catalogs& lists, size_t most) {
    std::map<std::string, int> weight;
    std::set<std::string> have;
    size_t told = 0;
    for (const auto& item : own) {
        if (!have.insert(item.id).second || item.genres.empty() || told >= kOwn) continue;
        // The newest counts twice as much as the oldest.
        for (const auto& genre : item.genres) weight[genre] += static_cast<int>(2 * kOwn - told);
        ++told;
    }
    std::vector<std::pair<int, std::string>> order;
    for (const auto& [genre, w] : weight) order.push_back({w, genre});
    std::stable_sort(order.begin(), order.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    if (order.size() > kGenres) order.resize(kGenres);
    Suggestions out;
    for (const auto& one : order) out.genres.push_back(one.second);

    std::vector<std::pair<int, const stremio::Item*>> found;
    std::set<std::string> seen;
    for (const auto& row : lists.rows)
        for (const auto& item : row.items) {
            if (item.poster.empty() || item.genres.empty() || have.count(item.id) || !seen.insert(item.id).second) continue;
            int score = 0, common = 0;
            for (const auto& [w, genre] : order)
                if (std::find(item.genres.begin(), item.genres.end(), genre) != item.genres.end()) score += w, ++common;
            // Two in common, or one of the two strongest.
            const auto has = [&](size_t n) { return n < order.size() && std::find(item.genres.begin(), item.genres.end(), order[n].second) != item.genres.end(); };
            if (common >= 2 || has(0) || has(1)) found.push_back({score, &item});
        }
    // Otherwise the order of the lists stays.
    std::stable_sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    for (size_t i = 0; i < std::min(most, found.size()); ++i) out.items.push_back(*found[i].second);
    return out;
}

}  // namespace app
