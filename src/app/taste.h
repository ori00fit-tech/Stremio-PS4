// What the add-ons said about the titles that were played here, and what of the loaded
// lists is like them. On this console only, by id and without names; never in the log.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "stremio/content.h"

namespace app {

class Taste {
public:
    explicit Taste(std::string path);  // "" for none

    void played(const stremio::Details& title);
    void forget(const std::string& id);
    void clear();
    // Fills in what the library does not keep: words, genres, the wide picture.
    void describe(stremio::Item& item) const;

    struct Suggestions {
        std::vector<std::string> genres;  // it goes by these, the strongest first
        std::vector<stremio::Item> items;
    };
    // `own`: the user's titles, those played last first. They are not suggested.
    static Suggestions suggest(const std::vector<stremio::Item>& own, const stremio::Catalogs& lists, size_t most);

private:
    void save() const;

    const std::string path_;
    std::vector<stremio::Item> known_;  // without names; the last one is the newest
};

}  // namespace app
