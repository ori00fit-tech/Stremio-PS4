// What the screens ask for. Every request returns at once; the content comes later.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "stremio/content.h"

namespace stremio {

class Library {
public:
    virtual ~Library() = default;

    virtual void load_board() = 0;
    // Rows of the board only get content when they are asked for, by Row::index.
    virtual void load_board_rows(int from, int to) = 0;
    virtual void search(const std::string& query) = 0;
    // `video` for an episode; a film needs none.
    virtual void open_details(const std::string& type, const std::string& id, const std::string& video) = 0;
    virtual void close_details() = 0;
    virtual void retry() = 0;

    // The newest content, never null. `version` grows with every change.
    virtual std::shared_ptr<const Catalogs> board() const = 0;
    virtual std::shared_ptr<const Catalogs> search_results() const = 0;
    virtual std::shared_ptr<const Details> details() const = 0;
    virtual uint32_t version() const = 0;
};

}  // namespace stremio
