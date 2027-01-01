#include "app/browse.h"

#include <algorithm>
#include <map>
#include <set>

namespace app {
namespace {
using stremio::Progress;

// "2020–2027" began in 2020.
std::string first_year(const std::string& text) {
    const bool good = text.size() >= 4 && std::all_of(text.begin(), text.begin() + 4, [](char c) { return c >= '0' && c <= '9'; });
    return good ? text.substr(0, 4) : "";
}

// "7.5" is 75; -1: nothing says it.
int tenths(const std::string& rating) {
    if (rating.empty() || rating[0] < '0' || rating[0] > '9') return -1;
    int out = 0;
    size_t i = 0;
    for (; i < rating.size() && i < 2 && rating[i] >= '0' && rating[i] <= '9'; ++i) out = out * 10 + rating[i] - '0';
    const bool part = i + 1 < rating.size() && rating[i] == '.' && rating[i + 1] >= '0' && rating[i + 1] <= '9';
    return out * 10 + (part ? rating[i + 1] - '0' : 0);
}

bool has(const std::vector<std::string>& all, const std::string& one) { return std::find(all.begin(), all.end(), one) != all.end(); }

// Those most titles have come first.
std::vector<std::string> most_first(const std::map<std::string, int>& counted) {
    std::vector<std::pair<std::string, int>> all(counted.begin(), counted.end());
    std::stable_sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    std::vector<std::string> out;
    for (const auto& one : all) out.push_back(one.first);
    return out;
}
}  // namespace

void Browse::take(std::shared_ptr<const stremio::Discover> lists) {
    lists_ = std::move(lists);
    all_.clear();
    for (const auto& item : lists_->items) all_.push_back(&item);
    progress_ = lists_->progress;
    error_ = lists_->error;
    sort_out();
}

void Browse::take(std::shared_ptr<const stremio::Catalogs> found) {
    found_ = std::move(found);
    all_.clear();
    std::set<std::string> seen;
    bool waiting = false, failed = false;
    error_.clear();
    for (const auto& row : found_->rows) {
        waiting |= row.progress == Progress::Loading || row.progress == Progress::Waiting;
        if (row.progress == Progress::Failed) failed = true, error_ = row.error;
        // Several add-ons know the same film.
        for (const auto& item : row.items)
            if (seen.insert(item.type + "\n" + item.id).second) all_.push_back(&item);
    }
    progress_ = waiting ? Progress::Loading : failed && all_.empty() ? Progress::Failed : Progress::Ready;
    sort_out();
}

void Browse::add(By by, std::vector<std::string> values, const std::string& now, bool with_all) {
    // What was chosen stays there, also when no title has it any more.
    if (!now.empty() && !has(values, now)) values.push_back(now);
    if (values.empty()) return;
    Filter filter;
    filter.by = by;
    if (with_all) values.insert(values.begin(), "");
    filter.at = static_cast<int>(std::max<std::ptrdiff_t>(0, std::find(values.begin(), values.end(), now) - values.begin()));
    filter.shown = values;
    filter.values = std::move(values);
    filters_.push_back(std::move(filter));
}

bool Browse::fits(const stremio::Item& item) const {
    if (!type_.empty() && item.type != type_) return false;
    if (!wish_.genre.empty() && !(lists_ && lists_->genre_asked) && !has(item.genres, wish_.genre)) return false;
    if (!wish_.year.empty() && !(lists_ && lists_->year_asked) && first_year(item.year) != wish_.year) return false;
    if (!rating_.empty() && tenths(item.rating) < (rating_[0] - '0') * 10) return false;
    return country_.empty() || has(item.countries, country_);
}

void Browse::sort_out() {
    std::map<std::string, int> types, genres, countries;
    std::set<std::string> years;
    bool rated = false;
    for (const auto* item : all_) {
        ++types[item->type];
        for (const auto& g : item->genres) ++genres[g];
        for (const auto& c : item->countries) ++countries[c];
        if (const std::string year = first_year(item->year); !year.empty()) years.insert(year);
        rated |= tenths(item->rating) > 0;
    }
    filters_.clear();
    if (lists_) {
        add(By::Type, lists_->types, lists_->type, false);
        Filter list;
        list.by = By::List;
        for (const auto& one : lists_->lists) {
            if (one.key == lists_->list) list.at = static_cast<int>(list.values.size());
            list.values.push_back(one.key);
            list.shown.push_back(one.title + "\n" + one.addon);
        }
        if (!list.values.empty()) filters_.push_back(std::move(list));
    } else if (types.size() > 1 || !type_.empty()) {
        add(By::Type, most_first(types), type_);
    }
    add(By::Genre, lists_ && !lists_->genres.empty() ? lists_->genres : most_first(genres), lists_ && lists_->genre_asked ? lists_->genre : wish_.genre);
    add(By::Year, lists_ && !lists_->years.empty() ? lists_->years : std::vector<std::string>(years.rbegin(), years.rend()), lists_ && lists_->year_asked ? lists_->year : wish_.year);
    if (rated || !rating_.empty()) add(By::Rating, {"9", "8", "7", "6", "5"}, rating_);
    add(By::Country, most_first(countries), country_);
    if (lists_)
        for (const auto& other : lists_->others) {
            add(By::Other, other.options, other.value, !other.required);
            if (!other.options.empty()) filters_.back().name = other.name;
        }
    items_.clear();
    for (const auto* item : all_)
        if (fits(*item)) items_.push_back(item);
}

bool Browse::choose(const Filter& filter, int option) {
    if (option < 0 || option >= static_cast<int>(filter.values.size())) return false;
    const std::string value = filter.values[static_cast<size_t>(option)];
    const bool offered = lists_ != nullptr;
    // The add-ons are asked when they know it, or knew what was chosen before.
    bool ask = false;
    switch (filter.by) {
        case By::Type:
            if (!offered) {
                type_ = value;
                break;
            }
            wish_.type = value;
            country_.clear();
            ask = true;
            break;
        case By::List:
            wish_.list = value;
            wish_.year.clear();  // or it would lead to the list that knows it
            wish_.others.clear();
            ask = true;
            break;
        case By::Genre:
            wish_.genre = value;
            ask = offered && (lists_->genre_asked || (has(lists_->genres, value) && !lists_->year_asked));
            break;
        case By::Year:
            // The list that has only years is left with the year.
            if (value.empty() && offered && lists_->year_asked) wish_.list.clear();
            wish_.year = value;
            ask = offered && (lists_->year_asked || has(lists_->years, value));
            break;
        case By::Rating: rating_ = value; break;
        case By::Country: country_ = value; break;
        case By::Other:
            wish_.others[filter.name] = value;
            ask = true;
            break;
    }
    if (ask) {
        // Until the answer comes there are only the filters.
        all_.clear();
        items_.clear();
        progress_ = Progress::Loading;
        error_.clear();
        for (auto& f : filters_)
            if (f.by == filter.by && f.name == filter.name) f.at = option;
        return true;
    }
    sort_out();
    return false;
}

const stremio::Wish& Browse::want(const std::string& type, const std::string& genre) {
    wish_ = {};
    wish_.type = type;
    wish_.genre = genre;
    rating_.clear();
    country_.clear();
    type_.clear();
    all_.clear();
    items_.clear();
    filters_.clear();  // they come with the titles
    progress_ = Progress::Loading;
    error_.clear();
    return wish_;
}

bool Browse::narrowed() const {
    return !type_.empty() || !wish_.genre.empty() || !wish_.year.empty() || !rating_.empty() || !country_.empty();
}

bool Browse::clear() {
    const bool ask = lists_ && (lists_->genre_asked || lists_->year_asked);
    if (lists_ && lists_->year_asked) wish_.list.clear();
    wish_.genre.clear();
    wish_.year.clear();
    rating_.clear();
    country_.clear();
    type_.clear();
    if (!ask) {
        sort_out();
        return false;
    }
    all_.clear();
    items_.clear();
    progress_ = Progress::Loading;
    return true;
}

}  // namespace app
