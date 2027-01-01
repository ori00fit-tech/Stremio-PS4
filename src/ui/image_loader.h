// Fetches, decodes and keeps the pictures of the screens in the background.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <tuple>

#include "network/disk_cache.h"
#include "network/troubled.h"
#include "network/web.h"
#include "platform/threads.h"
#include "ui/image.h"

namespace ui {

// Where the screens get their pictures from.
class Images {
public:
    virtual ~Images() = default;
    // The picture, or null while it is not there; asking makes it come. Has to be
    // asked for again with every drawing: what nobody asks for any more is skipped.
    virtual std::shared_ptr<const Image> get(const std::string& url, int width, int height) = 0;
    // The same for the name of a film, see decode_logo(). `ask`: make it come.
    virtual std::shared_ptr<const Image> logo(const std::string&, int, int, bool) { return nullptr; }
    // It was asked for and is not to be had, for now at least.
    virtual bool failed(const std::string&, int, int) { return false; }
};

class ImageLoader : public Images {
public:
    // `cache` is an existing folder, "" for none.
    ImageLoader(network::WebFactory web, const std::string& cache, std::function<void(const std::string&)> log);
    ~ImageLoader() override;

    std::shared_ptr<const Image> get(const std::string& url, int width, int height) override;
    std::shared_ptr<const Image> logo(const std::string& url, int width, int height, bool ask) override;
    bool failed(const std::string& url, int width, int height) override;
    // Call all the time, before drawing if there is something to draw. True when pictures have arrived since the last one.
    bool begin_frame();

    struct Stats {
        uint32_t loaded = 0, failed = 0, kept = 0;  // `kept`: came from the folder
        uint64_t decode_us = 0;
    };
    Stats stats() const;

private:
    using Key = std::tuple<std::string, int, int, bool>;  // the last: a logo
    enum class State { Queued, Working, Ready, Failed };
    struct Entry {
        State state = State::Queued;
        std::shared_ptr<const Image> image;
        uint32_t asked = 0;  // frame of the last get()
        uint32_t tries = 0;  // failed ones that may work later
        uint64_t again_at_us = 0;  // 0: never
    };
    static constexpr int kWorkers = 3;
    static constexpr size_t kMaxBytes = 96u << 20;

    std::shared_ptr<const Image> find(const Key& key, bool ask);
    void work();
    bool next(Key& key);
    void tidy();

    const network::WebFactory web_;
    network::Troubled troubled_;
    const network::DiskCache cache_;
    const std::function<void(const std::string&)> log_;  // failures, from any thread
    platform::Thread workers_[kWorkers];

    mutable platform::Mutex mutex_{"images"};  // guards everything below
    platform::Condition wanted_{"images"};
    std::map<Key, Entry> entries_;
    std::deque<Key> queue_;
    size_t bytes_ = 0;
    uint32_t frame_ = 1, failed_ = 0;  // `failed_`: to be tried again
    bool arrived_ = false, asked_ = false, stop_ = false;
    Stats stats_;
};

}  // namespace ui
