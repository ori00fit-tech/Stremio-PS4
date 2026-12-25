#include "network/network_io_ps4.h"

#include <algorithm>
#include <cstring>

namespace network {
namespace {

constexpr size_t kMaxPart = 64 * 1024 * 1024;
constexpr int kAttempts = 3;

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

NetworkIo::NetworkIo(HttpClient& client) : client_(client), pool_(client) {
    scePthreadMutexInit(&mutex_, nullptr, "network io");
}

NetworkIo::~NetworkIo() { scePthreadMutexDestroy(&mutex_); }

std::unique_ptr<player::ByteSource> NetworkIo::open(const std::string& address) {
    // A playlist comes from outside: it must not lead to local files or plain HTTP.
    if (cancelled_ || address.compare(0, 8, "https://") != 0) return nullptr;
    collect_closed();
    if (is_playlist(address)) {
        playlist_ = true;
        return open_whole(address);
    }
    if (!no_ranges_)
        if (auto file = open_ranges(address)) return file;
    // Too large to hold in memory, unless it is a part of a stream.
    return playlist_ && no_ranges_ ? open_whole(address) : nullptr;
}

std::unique_ptr<player::ByteSource> NetworkIo::open_ranges(const std::string& address) {
    auto file = std::make_shared<RemoteFile>(pool_, address);
    scePthreadMutexLock(&mutex_);
    files_.push_back(file);
    scePthreadMutexUnlock(&mutex_);
    if (cancelled_) return nullptr;
    if (file->open()) return std::make_unique<SharedFile>(std::move(file));
    const HttpResult e = file->last_error();
    no_ranges_ = e.status == 200;  // the server sends whole files only
    scePthreadMutexLock(&mutex_);
    error_ = e;
    ++stats_.requests;
    if (!no_ranges_) ++stats_.failures;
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

std::unique_ptr<player::ByteSource> NetworkIo::open_whole(const std::string& address) {
    for (int attempt = 0; attempt < kAttempts && !cancelled_; ++attempt) {
        HttpResult r = client_.get(address, kMaxPart, &request_);
        const bool ok = r.ok && r.status == 200;
        scePthreadMutexLock(&mutex_);
        ++stats_.requests;
        stats_.bytes += r.body.size();
        stats_.slowest_ms = std::max(stats_.slowest_ms, r.milliseconds);
        if (!ok && !cancelled_) {
            ++stats_.failures;
            error_ = r;
            error_.body.clear();
        }
        scePthreadMutexUnlock(&mutex_);
        if (ok) return std::make_unique<MemoryFile>(std::move(r.body));
        if (r.ok) break;  // the server's answer will not change
    }
    return nullptr;
}

void NetworkIo::cancel() {
    cancelled_ = true;
    HttpClient::abort(request_);
    scePthreadMutexLock(&mutex_);
    const auto files = files_;
    scePthreadMutexUnlock(&mutex_);
    for (const auto& file : files) file->cancel();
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
