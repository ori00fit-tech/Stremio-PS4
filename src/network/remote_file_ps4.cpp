#include "network/remote_file_ps4.h"

#include "app/log.h"

namespace network {
namespace {
constexpr uint32_t kBlock = 512 * 1024, kSlots = 24, kReadAhead = 8;
constexpr int kAttempts = 3;
constexpr size_t kStack = 512 * 1024;  // libSceHttp needs more than the default
constexpr uint32_t kPollUs = 100 * 1000;

uint64_t now_ms() { return sceKernelGetProcessTime() / 1000; }
}  // namespace

RemoteFile::RemoteFile(HttpClient& client, std::string url)
    : url_(std::move(url)), connection_(client), cache_(kBlock, kSlots, kReadAhead) {
    scePthreadMutexInit(&mutex_, nullptr, "remote file");
    scePthreadCondInit(&changed_, nullptr, "remote file");
}

RemoteFile::~RemoteFile() {
    cancel();
    if (running_) scePthreadJoin(thread_, nullptr);
    scePthreadCondDestroy(&changed_);
    scePthreadMutexDestroy(&mutex_);
}

bool RemoteFile::open() {
    error_ = connection_.open(url_);
    if (!error_.ok) return false;
    // The first block also tells the size of the file.
    uint64_t total = 0;
    uint32_t received = 0;
    const HttpResult r = connection_.get(0, kBlock - 1, cache_.begin(0), received, total);
    const uint64_t expected = total < kBlock ? total : kBlock;
    if (!r.ok || received != expected || total == 0) {
        cache_.finish(0, false);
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

    OrbisPthreadAttr attributes;
    scePthreadAttrInit(&attributes);
    scePthreadAttrSetstacksize(&attributes, kStack);
    const int rc = scePthreadCreate(&thread_, &attributes, thread_main, this, "remote file");
    scePthreadAttrDestroy(&attributes);
    if (rc < 0) {
        error_ = {};
        error_.step = "scePthreadCreate";
        error_.error = rc;
        return false;
    }
    running_ = true;
    return true;
}

void RemoteFile::cancel() {
    stop_ = true;
    connection_.abort();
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

void* RemoteFile::thread_main(void* self) {
    static_cast<RemoteFile*>(self)->run();
    return nullptr;
}

void RemoteFile::run() {
    int attempts = 0;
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
        const HttpResult r = connection_.get(first, first + want - 1, data, received, total);
        const bool ok = r.ok && received == want && total == size_;
        if (!ok && !stop_) {
            sceKernelUsleep(200 * 1000);
            connection_.open(url_);  // a broken connection does not recover
        }

        scePthreadMutexLock(&mutex_);
        cache_.finish(block, ok);
        ++stats_.requests;
        stats_.bytes += received;
        stats_.busy_ms += r.milliseconds;
        if (r.milliseconds > stats_.slowest_ms) stats_.slowest_ms = r.milliseconds;
        if (ok) {
            attempts = 0;
        } else if (!stop_) {
            ++stats_.failures;
            error_ = r;
            if (++attempts == kAttempts) failed_ = true;
        }
        scePthreadCondBroadcast(&changed_);
    }
    scePthreadMutexUnlock(&mutex_);
}

RemoteFile::Stats RemoteFile::stats() const {
    scePthreadMutexLock(&mutex_);
    const Stats s = stats_;
    scePthreadMutexUnlock(&mutex_);
    return s;
}

}  // namespace network
