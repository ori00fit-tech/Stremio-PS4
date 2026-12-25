#include "network/remote_file_ps4.h"

#include <algorithm>

namespace network {
namespace {
constexpr uint32_t kBlock = 256 * 1024, kSlots = 48, kReadAhead = 32;
constexpr int kAttempts = 3;
constexpr size_t kStack = 512 * 1024;  // libSceHttp needs more than the default
constexpr uint32_t kPollUs = 100 * 1000;

// Too many requests, or overloaded. It answers again after a while.
bool is_busy(const HttpResult& r) { return r.status == 429 || r.status == 503; }
constexpr int kBusyTimes = 8;

uint64_t now_ms() { return sceKernelGetProcessTime() / 1000; }
}  // namespace

RemoteFile::RemoteFile(ConnectionPool& pool, std::string url)
    : pool_(pool), url_(std::move(url)), cache_(kBlock, kSlots, kReadAhead) {
    scePthreadMutexInit(&mutex_, nullptr, "remote file");
    scePthreadCondInit(&changed_, nullptr, "remote file");
    for (Fetcher& f : fetchers_) {
        f.file = this;
        f.connection = pool_.take();
    }
}

RemoteFile::~RemoteFile() {
    cancel();
    for (Fetcher& f : fetchers_) {
        if (f.started) scePthreadJoin(f.thread, nullptr);
        pool_.give(std::move(f.connection));
    }
    scePthreadCondDestroy(&changed_);
    scePthreadMutexDestroy(&mutex_);
}

bool RemoteFile::open() {
    RangeConnection& connection = *fetchers_[0].connection;
    error_ = connection.open(url_);
    if (!error_.ok) return false;
    // The first block also tells the size of the file.
    uint64_t total = 0;
    uint32_t received = 0;
    uint8_t* data = cache_.begin(0);
    HttpResult r = connection.get(0, kBlock - 1, data, received, total);
    if (!r.ok && r.status == 0 && !stop_) {
        // The server may have closed a connection that was kept for a while.
        connection.close();
        if (connection.open(url_).ok) r = connection.get(0, kBlock - 1, data, received, total);
    }
    for (int times = 0; is_busy(r) && wait_for_busy_server(times);) {
        connection.close();  // what was not read of its answer is in the way
        if (connection.open(url_).ok) r = connection.get(0, kBlock - 1, data, received, total);
    }
    const uint64_t expected = total < kBlock ? total : kBlock;
    if (!r.ok || received != expected || total == 0) {
        cache_.finish(0, false);
        connection.close();
        error_ = r;
        if (r.ok) {
            error_.ok = false;
            error_.step = "incomplete first block";
        }
        return false;
    }
    cache_.set_file_size(total);
    cache_.finish(0, true);
    size_ = total;
    stats_.requests = 1;
    stats_.bytes = received;
    stats_.busy_ms = stats_.slowest_ms = r.milliseconds;

    const uint64_t more = (total - 1) / kBlock;  // blocks after the first
    OrbisPthreadAttr attributes;
    scePthreadAttrInit(&attributes);
    scePthreadAttrSetstacksize(&attributes, kStack);
    scePthreadMutexLock(&mutex_);
    int rc = 0;
    for (uint64_t i = 0; i < std::min<uint64_t>(more, kConnections); ++i) {
        Fetcher& f = fetchers_[i];
        rc = scePthreadCreate(&f.thread, &attributes, thread_main, &f, "remote file");
        if (rc < 0) break;
        f.started = true;
        ++running_;
    }
    const bool ok = more == 0 || running_ > 0;
    if (!ok) {
        error_ = {};
        error_.step = "scePthreadCreate";
        error_.error = rc;
    }
    scePthreadMutexUnlock(&mutex_);
    scePthreadAttrDestroy(&attributes);
    return ok;
}

void RemoteFile::cancel() {
    stop_ = true;
    for (Fetcher& f : fetchers_) f.connection->abort();
    scePthreadMutexLock(&mutex_);
    scePthreadCondBroadcast(&changed_);
    scePthreadMutexUnlock(&mutex_);
}

int32_t RemoteFile::read(uint64_t position, uint8_t* out, uint32_t size) {
    const uint64_t total = size_;
    if (position >= total) return 0;
    if (size > total - position) size = static_cast<uint32_t>(total - position);

    uint32_t done = 0;
    uint64_t waiting_since = 0;
    scePthreadMutexLock(&mutex_);
    while (done < size && !stop_ && !failed_) {
        const uint32_t n = cache_.read(position + done, out + done, size - done);
        done += n;
        if (n > 0) continue;
        if (waiting_since == 0) {
            waiting_since = now_ms();
            ++stats_.waits;
        }
        scePthreadCondBroadcast(&changed_);  // the fetcher now has a more urgent block
        scePthreadCondTimedwait(&changed_, &mutex_, kPollUs);
    }
    if (waiting_since != 0) {
        const auto waited = static_cast<uint32_t>(now_ms() - waiting_since);
        if (waited > stats_.longest_wait_ms) stats_.longest_wait_ms = waited;
        scePthreadCondBroadcast(&changed_);
    }
    scePthreadMutexUnlock(&mutex_);
    return done == size ? static_cast<int32_t>(done) : -1;
}

void* RemoteFile::thread_main(void* argument) {
    auto* fetcher = static_cast<Fetcher*>(argument);
    fetcher->file->run(*fetcher->connection);
    return nullptr;
}

bool RemoteFile::wait_for_busy_server(int& times) {
    if (++times > kBusyTimes) return false;
    const uint64_t until = now_ms() + static_cast<uint64_t>(std::min(times, 4)) * 1000;
    while (!stop_ && now_ms() < until) sceKernelUsleep(50 * 1000);
    return !stop_;
}

void RemoteFile::run(RangeConnection& connection) {
    int attempts = 0, busy = 0;
    connection.open(url_);  // a failure shows in get()
    scePthreadMutexLock(&mutex_);
    while (!stop_ && !failed_) {
        uint64_t block = 0;
        if (!cache_.next(block)) {
            scePthreadCondTimedwait(&changed_, &mutex_, kPollUs);
            continue;
        }
        uint8_t* data = cache_.begin(block);
        const uint32_t want = cache_.length(block);
        scePthreadMutexUnlock(&mutex_);

        uint64_t total = 0;
        uint32_t received = 0;
        const uint64_t first = block * kBlock;
        const HttpResult r = connection.get(first, first + want - 1, data, received, total);
        const bool ok = r.ok && received == want && total == size_;
        if (!ok) {
            connection.close();  // a broken connection does not recover
            if (is_busy(r) && wait_for_busy_server(busy)) attempts = 0;
            else if (!stop_) sceKernelUsleep(200 * 1000);
            if (!stop_) connection.open(url_);
        }

        scePthreadMutexLock(&mutex_);
        cache_.finish(block, ok);
        ++stats_.requests;
        stats_.bytes += received;
        stats_.busy_ms += r.milliseconds;
        if (r.milliseconds > stats_.slowest_ms) stats_.slowest_ms = r.milliseconds;
        if (ok) {
            attempts = busy = 0;
        } else if (!stop_) {
            ++stats_.failures;
            error_ = r;
            // A server may allow fewer connections; the others go on.
            if (!(is_busy(r) && busy <= kBusyTimes) && ++attempts >= kAttempts) {
                failed_ = --running_ == 0;
                break;
            }
        }
        scePthreadCondBroadcast(&changed_);
    }
    scePthreadCondBroadcast(&changed_);
    scePthreadMutexUnlock(&mutex_);
}

HttpResult RemoteFile::last_error() const {
    scePthreadMutexLock(&mutex_);
    const HttpResult r = error_;
    scePthreadMutexUnlock(&mutex_);
    return r;
}

RemoteFile::Stats RemoteFile::stats() const {
    scePthreadMutexLock(&mutex_);
    const Stats s = stats_;
    scePthreadMutexUnlock(&mutex_);
    return s;
}

}  // namespace network
