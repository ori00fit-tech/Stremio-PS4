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
class SharedFile : public player::ByteSource {
public:
    explicit SharedFile(std::shared_ptr<RemoteFile> file) : file_(std::move(file)) {}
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

NetworkIo::NetworkIo(HttpClient& client) : client_(client) {
    scePthreadMutexInit(&mutex_, nullptr, "network io");
}

NetworkIo::~NetworkIo() { scePthreadMutexDestroy(&mutex_); }

std::unique_ptr<player::ByteSource> NetworkIo::open(const std::string& address) {
    // A playlist comes from outside: it must not lead to local files or plain HTTP.
    if (cancelled_ || address.compare(0, 8, "https://") != 0) return nullptr;
    scePthreadMutexLock(&mutex_);
    const bool parts = stats_.requests > 0 || is_playlist(address);
    scePthreadMutexUnlock(&mutex_);
    if (parts) return open_part(address);

    auto file = std::make_shared<RemoteFile>(client_, address);
    scePthreadMutexLock(&mutex_);
    file_ = file;
    scePthreadMutexUnlock(&mutex_);
    if (cancelled_) return nullptr;
    if (!file->open()) {
        scePthreadMutexLock(&mutex_);
        error_ = file->last_error();
        scePthreadMutexUnlock(&mutex_);
        return nullptr;
    }
    return std::make_unique<SharedFile>(std::move(file));
}

std::unique_ptr<player::ByteSource> NetworkIo::open_part(const std::string& address) {
    for (int attempt = 0; attempt < kAttempts && !cancelled_; ++attempt) {
        HttpResult r = client_.get(address, kMaxPart, &request_);
        const bool ok = r.ok && r.status == 200;
        scePthreadMutexLock(&mutex_);
        ++stats_.requests;
        stats_.bytes += r.body.size();
        stats_.busy_ms += r.milliseconds;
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
    const auto file = file_;
    scePthreadMutexUnlock(&mutex_);
    if (file) file->cancel();
}

NetworkIo::Stats NetworkIo::stats() const {
    scePthreadMutexLock(&mutex_);
    Stats s = stats_;
    const auto file = file_;
    scePthreadMutexUnlock(&mutex_);
    if (file) {
        const auto f = file->stats();
        s = {f.requests, f.failures, f.bytes, f.busy_ms, f.slowest_ms};
    }
    return s;
}

}  // namespace network
