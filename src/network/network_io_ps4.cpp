#include "network/network_io_ps4.h"

#include <algorithm>
#include <cstring>

#include "network/web.h"

namespace network {
namespace {

constexpr size_t kMaxSmall = 8 * 1024 * 1024;
constexpr int kRedirects = 5;

class MemoryFile : public player::ByteSource {
public:
    explicit MemoryFile(std::string data) : data_(std::move(data)) {}
    uint64_t size() const override { return data_.size(); }
    int32_t read(uint64_t position, uint8_t* out, uint32_t size) override {
        if (position >= data_.size()) return 0;
        const size_t n = std::min<size_t>(size, data_.size() - static_cast<size_t>(position));
        std::memcpy(out, data_.data() + position, n);
        return static_cast<int32_t>(n);
    }
    void cancel() override {}

private:
    std::string data_;
};

// The player owns this; NetworkIo keeps the file itself for cancel() and stats().
// It may be closed before its end, then nothing more is to be fetched.
class SharedFile : public player::ByteSource {
public:
    explicit SharedFile(std::shared_ptr<RemoteFile> file) : file_(std::move(file)) {}
    ~SharedFile() override { file_->cancel(); }
    uint64_t size() const override { return file_->size(); }
    int32_t read(uint64_t position, uint8_t* out, uint32_t size) override {
        return file_->read(position, out, size);
    }
    void cancel() override { file_->cancel(); }

private:
    std::shared_ptr<RemoteFile> file_;
};

bool is_playlist(const std::string& address) {
    return address.substr(0, address.find_first_of("?#")).find(".m3u8") != std::string::npos;
}

}  // namespace

NetworkIo::NetworkIo(HttpClient& client, std::string home) : client_(client), home_(std::move(home)), pool_(client) {
    scePthreadMutexInit(&mutex_, nullptr, "network io");
}

NetworkIo::~NetworkIo() { scePthreadMutexDestroy(&mutex_); }

bool NetworkIo::allowed(const std::string& address) const {
    return address.compare(0, 8, "https://") == 0 || (!home_.empty() && server_of(address) == home_);
}

std::unique_ptr<player::ByteSource> NetworkIo::open(const std::string& address) {
    // A playlist comes from outside: it must not lead to local files or plain HTTP.
    if (canceller_.cancelled() || !allowed(address)) return nullptr;
    collect_closed();
    if (is_playlist(address) || std::find(playlists_.begin(), playlists_.end(), address) != playlists_.end()) {
        playlist_ = true;
        return open_whole(address);
    }
    if (!no_ranges_)
        if (auto file = open_ranges(address)) {
            uint8_t start[10];
            const int32_t n = playlist_ ? 0 : file->read(0, start, sizeof start);
            if (n <= 0 || !looks_like_playlist(std::string(start, start + n))) return file;
            // Whole, for the address it really comes from.
            file.reset();
            playlists_.push_back(address);
            playlist_ = true;
            return open_whole(address);
        }
    if (!no_ranges_) return nullptr;
    return playlist_ ? open_whole(address) : open_small(address);
}

// A server without ranges: a playlist or a short clip still plays, a film is too
// large to hold in memory.
std::unique_ptr<player::ByteSource> NetworkIo::open_small(const std::string& address) {
    collect_closed();  // the attempt with a range is not the last error any more
    auto file = open_whole(address, kMaxSmall);
    if (!file) return nullptr;
    std::string start(512, '\0');
    start.resize(static_cast<size_t>(std::max(0, file->read(0, reinterpret_cast<uint8_t*>(start.data()), 512))));
    if (looks_like_playlist(start)) {
        playlists_.push_back(address);
        playlist_ = true;
    } else if (looks_like_page(start)) {
        scePthreadMutexLock(&mutex_);
        error_ = {};
        error_.status = 200;
        error_.step = kPageStep;
        scePthreadMutexUnlock(&mutex_);
        return nullptr;
    }
    return file;
}

std::unique_ptr<player::ByteSource> NetworkIo::open_ranges(const std::string& address) {
    HttpResult e;
    std::string url = address;
    for (int hop = 0; hop <= kRedirects && !url.empty() && allowed(url); ++hop) {
        auto file = std::make_shared<RemoteFile>(pool_, url, !home_.empty());
        scePthreadMutexLock(&mutex_);
        files_.push_back(file);
        scePthreadMutexUnlock(&mutex_);
        if (canceller_.cancelled()) return nullptr;
        if (file->open(worked_)) {
            worked_ = true;
            return std::make_unique<SharedFile>(std::move(file));
        }
        e = file->last_error();
        if (e.status / 100 != 3) break;
        url = redirect_target(url, e.location);
    }
    no_ranges_ = e.status == 200;  // the server sends whole files only
    scePthreadMutexLock(&mutex_);
    error_ = e;  // the file has counted it
    scePthreadMutexUnlock(&mutex_);
    return nullptr;
}

// Keeps the numbers of the files the player has closed and frees their memory.
void NetworkIo::collect_closed() {
    std::vector<std::shared_ptr<RemoteFile>> closed;
    scePthreadMutexLock(&mutex_);
    for (size_t i = 0; i < files_.size();) {
        if (files_[i].use_count() > 1) {
            ++i;
            continue;
        }
        const auto f = files_[i]->stats();
        stats_.requests += f.requests;
        stats_.failures += f.failures;
        stats_.bytes += f.bytes;
        stats_.slowest_ms = std::max(stats_.slowest_ms, f.slowest_ms);
        closed.push_back(std::move(files_[i]));
        files_.erase(files_.begin() + static_cast<std::ptrdiff_t>(i));
    }
    scePthreadMutexUnlock(&mutex_);
    // `closed` waits for the fetchers here, without the lock.
}

std::unique_ptr<player::ByteSource> NetworkIo::open_whole(const std::string& address, size_t most) {
    std::string url = address;
    Patience patience;
    for (int hop = 0; !canceller_.cancelled();) {
        HttpResult r = client_.get(url, most, &canceller_);
        if (r.ok && r.status / 100 == 3 && ++hop <= kRedirects) {
            const std::string next = redirect_target(url, r.location);
            if (!next.empty() && allowed(next)) {
                url = next;
                continue;
            }
        }
        const bool ok = r.ok && r.status == 200;
        scePthreadMutexLock(&mutex_);
        ++stats_.requests;
        stats_.bytes += r.body.size();
        stats_.slowest_ms = std::max(stats_.slowest_ms, r.milliseconds);
        if (!ok && !canceller_.cancelled()) {
            ++stats_.failures;
            error_ = r;
            error_.body.clear();
        }
        scePthreadMutexUnlock(&mutex_);
        // The player looks for the parts next to the address it knows.
        if (ok && url != address && looks_like_playlist(r.body)) r.body = absolute_playlist(r.body, url);
        if (ok) {
            worked_ = true;
            playlist_busy_ = false;
            return std::make_unique<MemoryFile>(std::move(r.body));
        }
        // Without it FFmpeg would leave the part out and jump on in the film.
        playlist_busy_ = is_busy(r.status);
        const uint32_t pause_ms = patience.failed(sceKernelGetProcessTime() / 1000);
        const uint32_t wait = playlist_busy_ ? busy_pause_ms(r.retry_after) : pause_ms;
        if (r.status == 200 && r.error == 0) break;  // too large: it will not get smaller
        if (!may_pass(r.status, r.error, r.cause()) ||
            patience.failing_ms(sceKernelGetProcessTime() / 1000) + wait > opening_limit_ms(worked_, r.status))
            break;
        const uint64_t until = sceKernelGetProcessTime() + uint64_t{wait} * 1000;
        while (!canceller_.cancelled() && sceKernelGetProcessTime() < until) sceKernelUsleep(50 * 1000);
    }
    playlist_busy_ = false;
    return nullptr;
}

void NetworkIo::cancel() {
    canceller_.cancel();
    scePthreadMutexLock(&mutex_);
    const auto files = files_;
    scePthreadMutexUnlock(&mutex_);
    for (const auto& file : files) file->cancel();
}

HttpResult NetworkIo::last_error() const {
    scePthreadMutexLock(&mutex_);
    HttpResult e = error_;
    const auto files = files_;
    scePthreadMutexUnlock(&mutex_);
    for (const auto& file : files)
        if (const HttpResult f = file->last_error(); f.status != 0 || f.error != 0) e = f;
    return e;
}

bool NetworkIo::server_busy() const {
    if (playlist_busy_) return true;
    scePthreadMutexLock(&mutex_);
    const bool busy = std::any_of(files_.begin(), files_.end(), [](const auto& f) { return f->server_busy(); });
    scePthreadMutexUnlock(&mutex_);
    return busy;
}

NetworkIo::Stats NetworkIo::stats() const {
    scePthreadMutexLock(&mutex_);
    Stats s = stats_;
    const auto files = files_;
    scePthreadMutexUnlock(&mutex_);
    for (const auto& file : files) {
        const auto f = file->stats();
        s.requests += f.requests;
        s.failures += f.failures;
        s.bytes += f.bytes;
        s.slowest_ms = std::max(s.slowest_ms, f.slowest_ms);
    }
    return s;
}

}  // namespace network
