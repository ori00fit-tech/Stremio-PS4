#include "ui/image_loader.h"

#include <algorithm>
#include <ctime>

namespace ui {
namespace {
constexpr uint32_t kCachePlaces = 2048;  // about 100 MB of posters
constexpr size_t kMaxFile = 8 * 1024 * 1024;
constexpr uint32_t kForgetFailed = 600;  // drawings without it
constexpr uint64_t kFirstRetryUs = 2000 * 1000, kLongestRetryUs = 60 * 1000 * 1000;
}  // namespace

ImageLoader::ImageLoader(network::WebFactory web, const std::string& cache,
                         std::function<void(const std::string&)> log)
    : web_(std::move(web)), cache_(cache, kCachePlaces), log_(std::move(log)) {
    for (auto& worker : workers_) worker.start("images", 256 * 1024, [this] { work(); });
}

ImageLoader::~ImageLoader() {
    {
        const platform::Lock lock(mutex_);
        stop_ = true;
        wanted_.wake_all();
    }
    for (auto& worker : workers_) worker.join();
}

std::shared_ptr<const Image> ImageLoader::get(const std::string& url, int width, int height) {
    return find({url, width, height, false}, true);
}

std::shared_ptr<const Image> ImageLoader::logo(const std::string& url, int width, int height, bool ask) {
    return find({url, width, height, true}, ask);
}

std::shared_ptr<const Image> ImageLoader::find(const Key& key, bool ask) {
    if (std::get<0>(key).empty()) return nullptr;
    const platform::Lock lock(mutex_);
    if (!ask && entries_.count(key) == 0) return nullptr;
    const auto [at, fresh] = entries_.try_emplace(key);
    at->second.asked = frame_;
    asked_ = true;
    if (fresh) {
        queue_.push_back(key);
        wanted_.wake_one();
    }
    return at->second.image;
}

bool ImageLoader::failed(const std::string& url, int width, int height) {
    const platform::Lock lock(mutex_);
    const auto at = entries_.find(Key{url, width, height, false});
    return at != entries_.end() && (at->second.state == State::Failed || (at->second.tries > 0 && at->second.state != State::Ready));
}

bool ImageLoader::begin_frame() {
    const platform::Lock lock(mutex_);
    // Only drawings count: nothing has gone off a screen that stands still.
    if (asked_) {
        asked_ = false;
        ++frame_;
        tidy();
    }
    // What failed because of the network and is still wanted.
    if (failed_ > 0) {
        const uint64_t now = platform::now_us();
        for (auto& [key, entry] : entries_)
            if (entry.state == State::Failed && entry.again_at_us != 0 && now >= entry.again_at_us && frame_ - entry.asked <= 1) {
                entry.state = State::Queued;
                --failed_;
                queue_.push_back(key);
                wanted_.wake_one();
            }
    }
    const bool arrived = arrived_;
    arrived_ = false;
    return arrived;
}

ImageLoader::Stats ImageLoader::stats() const {
    const platform::Lock lock(mutex_);
    return stats_;
}

// Drops what has not been on screen for longest.
void ImageLoader::tidy() {
    for (auto at = entries_.begin(); at != entries_.end();) {
        if (at->second.state == State::Failed && frame_ - at->second.asked > kForgetFailed) {
            if (at->second.again_at_us != 0) --failed_;
            at = entries_.erase(at);
        } else ++at;
    }
    while (bytes_ > kMaxBytes) {
        auto oldest = entries_.end();
        for (auto at = entries_.begin(); at != entries_.end(); ++at)
            if (at->second.state == State::Ready && (oldest == entries_.end() || at->second.asked < oldest->second.asked))
                oldest = at;
        if (oldest == entries_.end() || frame_ - oldest->second.asked < 3) return;  // all on screen
        bytes_ -= oldest->second.image->pixels.size() * 4;
        entries_.erase(oldest);
    }
}

// With mutex_ held. Skips what has gone off the screen meanwhile.
bool ImageLoader::next(Key& key) {
    while (!queue_.empty()) {
        key = std::move(queue_.front());
        queue_.pop_front();
        const auto at = entries_.find(key);
        if (at == entries_.end()) continue;
        if (frame_ - at->second.asked > 2) {
            entries_.erase(at);
            continue;
        }
        at->second.state = State::Working;
        return true;
    }
    return false;
}

void ImageLoader::work() {
    const auto web = web_();
    for (;;) {
        Key key;
        {
            const platform::Lock lock(mutex_);
            while (!stop_ && !next(key)) wanted_.wait(mutex_);
            if (stop_) return;
        }
        const std::string& url = std::get<0>(key);
        const bool secret = network::is_private(url);
        const std::string shown = secret ? network::server_of(url) : url;
        std::string file;
        int64_t stored_at = 0;
        bool may_work_later = false;
        const bool kept = !secret && cache_.load(url, file, stored_at);
        if (!kept) {
            network::Reply reply;
            const uint64_t began = platform::now_us();
            const bool asked = !troubled_.known(url, reply, began);
            if (asked) {
                reply = web->get(url, kMaxFile);
                troubled_.answered(url, reply, began, platform::now_us());
            }
            if (reply.status == 200) file = std::move(reply.body);
            may_work_later = reply.status == 0 || reply.status == 429 || reply.status >= 500;
            if (asked && reply.status != 200) log_("image: " + shown + ": " + (reply.status ? "HTTP " + std::to_string(reply.status) : reply.error));
        }
        const uint64_t start = platform::now_us();
        auto image = std::make_shared<Image>();
        const bool ok = !file.empty() && (std::get<3>(key) ? decode_logo : decode_image)(file, std::get<1>(key), std::get<2>(key), *image);
        const uint64_t took = platform::now_us() - start;
        if (!ok && !file.empty()) log_("image: " + shown + ": unknown format");
        if (ok && !kept && !secret) cache_.store(url, file, static_cast<int64_t>(std::time(nullptr)));

        const platform::Lock lock(mutex_);
        Entry& entry = entries_[key];
        entry.state = ok ? State::Ready : State::Failed;
        if (ok) {
            bytes_ += image->pixels.size() * 4;
            entry.image = std::move(image);
            stats_.decode_us += took;
        }
        ++(ok ? stats_.loaded : stats_.failed);
        entry.again_at_us = 0;
        if (!ok && may_work_later) {
            entry.again_at_us = platform::now_us() + std::min(kFirstRetryUs << std::min(2 * entry.tries, 10u), kLongestRetryUs);
            ++entry.tries;
            ++failed_;
        }
        if (kept) ++stats_.kept;
        if (ok) arrived_ = true;
    }
}

}  // namespace ui
