#include "ui/image_loader.h"

#include <ctime>

namespace ui {
namespace {
constexpr uint32_t kCachePlaces = 2048;  // about 100 MB of posters
constexpr size_t kMaxFile = 8 * 1024 * 1024;
constexpr uint32_t kForgetFailed = 600;  // frames until a failed picture is tried again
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
    if (url.empty()) return nullptr;
    const platform::Lock lock(mutex_);
    const Key key(url, width, height);
    const auto [at, fresh] = entries_.try_emplace(key);
    at->second.asked = frame_;
    if (fresh) {
        queue_.push_back(key);
        wanted_.wake_one();
    }
    return at->second.image;
}

bool ImageLoader::begin_frame() {
    const platform::Lock lock(mutex_);
    ++frame_;
    tidy();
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
        if (at->second.state == State::Failed && frame_ - at->second.asked > kForgetFailed) at = entries_.erase(at);
        else ++at;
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
        const bool kept = !secret && cache_.load(url, file, stored_at);
        if (!kept) {
            network::Reply reply = web->get(url, kMaxFile);
            if (reply.status == 200) file = std::move(reply.body);
            else log_("image: " + shown + ": " + (reply.status ? "HTTP " + std::to_string(reply.status) : reply.error));
        }
        const uint64_t start = platform::now_us();
        auto image = std::make_shared<Image>();
        const bool ok = !file.empty() && decode_image(file, std::get<1>(key), std::get<2>(key), *image);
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
        if (kept) ++stats_.kept;
        arrived_ = true;
    }
}

}  // namespace ui
