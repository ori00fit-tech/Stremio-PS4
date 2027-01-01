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
    // Looks through the lists of the add-ons, from the beginning; then page by page.
    virtual void discover(const Wish& wish) = 0;
    virtual void discover_more() = 0;
    // `video` for an episode; a film needs none.
    virtual void open_details(const std::string& type, const std::string& id, const std::string& video) = 0;
    virtual void close_details() = 0;
    // Its sources are probably wanted soon: they are asked for now and kept for some minutes.
    // `video` as above.
    // Asks for languages() of a film or an episode.
    virtual void look_for_languages(const std::string& type, const std::string& video) = 0;
    virtual void ahead(const std::string& type, const std::string& id, const std::string& video) = 0;
    // The next page asks all add-ons, also those that just failed.
    virtual void ask_all() = 0;
    // The lists of the home screen again; `all`: also what is kept of them. Without it only
    // what is missing comes from the network.
    virtual void retry(bool all) = 0;

    // The film of the open title that is being played; `url` is that of its stream.
    // Nothing is kept of one that never showed a picture.
    virtual void play_started(const std::string& url) = 0;
    virtual void play_at(uint64_t ms, uint64_t length_ms, bool jumped) = 0;  // about once a second
    virtual void play_ended(bool failed) = 0;
    // Takes a title out of the row of unfinished ones, or out of the history.
    virtual void stop_watching(const std::string& id) = 0;
    virtual void forget(const std::string& id) = 0;

    // Looks what is at an address, as people write it: addon_page() has the answer.
    virtual void check_addon(const std::string& address) = 0;
    virtual void close_addon() = 0;
    virtual void install_addon() = 0;  // the one that was found
    virtual void remove_addon(const std::string& url) = 0;
    virtual void restore_addons() = 0;  // those of a new console

    // Puts the open title into the library, or takes it out.
    virtual void save(bool saved) = 0;
    virtual void keep(const std::string& id, bool saved) = 0;  // a title of one of the lists
    // Marks an episode of the open series.
    virtual void set_watched(const std::string& video, bool watched) = 0;
    // Signing in: account() has a code that the user confirms on a phone, and changes once
    // that was found out by check_sign_in().
    virtual void sign_in() = 0;
    virtual void check_sign_in() = 0;
    virtual void cancel_sign_in() = 0;
    virtual void sign_out() = 0;
    // The streaming server, as people write its address; "" for none. server() has the answer.
    virtual void set_server(const std::string& address) = 0;
    // Whether this console gets torrents itself, when there is no streaming server.
    virtual void set_torrents(bool on) = 0;
    virtual void sync() = 0;  // exchanges the library and the add-ons with the account

    // The newest content, never null. `version` grows with every change.
    virtual std::shared_ptr<const Catalogs> board() const = 0;
    virtual std::shared_ptr<const Catalogs> search_results() const = 0;
    virtual std::shared_ptr<const Discover> discovered() const = 0;
    virtual std::shared_ptr<const Catalogs> history() const = 0;  // the last played first
    virtual std::shared_ptr<const Details> details() const = 0;
    virtual std::shared_ptr<const AddonSubtitles> subtitles() const = 0;
    virtual std::shared_ptr<const Languages> languages() const = 0;
    virtual std::shared_ptr<const Addons> addons() const = 0;
    virtual std::shared_ptr<const AddonPage> addon_page() const = 0;
    virtual std::shared_ptr<const Catalogs> library() const = 0;
    virtual std::shared_ptr<const Account> account() const = 0;
    virtual std::shared_ptr<const Server> server() const = 0;
    virtual uint32_t version() const = 0;
};

}  // namespace stremio
