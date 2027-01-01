// What a page of many titles shows, and by what it is narrowed: the lists of the add-ons,
// or what a search has found. Add-ons do what they offer; the rest is done here, with what
// has come so far. A filter is only there when the titles say what it asks.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "stremio/content.h"

namespace app {

enum class By { Type, List, Genre, Year, Rating, Country, Other };

struct Filter {
    By by = By::Type;
    std::string name;                 // of an Other
    std::vector<std::string> values;  // "" is all of them
    std::vector<std::string> shown;   // of a List: name and add-on; else like `values`
    int at = 0;
};

class Browse {
public:
    void take(std::shared_ptr<const stremio::Discover> lists);
    void take(std::shared_ptr<const stremio::Catalogs> found);

    const std::vector<Filter>& filters() const { return filters_; }
    const std::vector<const stremio::Item*>& items() const { return items_; }
    size_t looked() const { return all_.size(); }  // titles, with those that were left out
    bool there() const { return lists_ || found_; }
    bool more() const { return lists_ && lists_->more; }
    stremio::Progress progress() const { return progress_; }
    const std::string& error() const { return error_; }

    // True when the add-ons have to be asked: for wish(). Then the old titles are gone.
    bool choose(const Filter& filter, int option);
    // Starts anew with the titles of one kind: for the add-ons.
    const stremio::Wish& want(const std::string& type, const std::string& genre);
    bool narrowed() const;
    bool clear();  // the same
    const stremio::Wish& wish() const { return wish_; }

private:
    void sort_out();
    bool fits(const stremio::Item& item) const;
    void add(By by, std::vector<std::string> values, const std::string& now, bool with_all = true);

    std::shared_ptr<const stremio::Discover> lists_;
    std::shared_ptr<const stremio::Catalogs> found_;
    std::vector<const stremio::Item*> all_, items_;
    std::vector<Filter> filters_;
    stremio::Progress progress_ = stremio::Progress::Loading;
    std::string error_;
    stremio::Wish wish_;
    std::string rating_, country_, type_;  // `type_`: of a search
};

}  // namespace app
