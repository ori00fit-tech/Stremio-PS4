#include "network/remote_file_ps4.h"

#include <algorithm>

#include "app/log.h"

namespace network {
namespace {
constexpr uint32_t kBlock = 256 * 1024, kSlots = 48, kReadAhead = 32;
constexpr int kAttempts = 3;
constexpr size_t kStack = 512 * 1024;  // libSceHttp needs more than the default
constexpr uint32_t kPollUs = 100 * 1000;
constexpr uint64_t kCalmMs = 60 * 1000;  // servers count the requests of a minute

uint64_t now_ms() { return sceKernelGetProcessTime() / 1000; }
}  // namespace

RemoteFile::RemoteFile(ConnectionPool& pool, std::string url, bool gathers)
    : pool_(pool), url_(std::move(url)), gathers_(gathers), cache_(kBlock, kSlots, kReadAhead) {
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

bool RemoteFile::open(bool worked_before) {
    RangeConnection& connection = *fetchers_[0].connection;
    // The first block also tells the size of the file.
    uint64_t total = 0;
    uint32_t received = 0;
    uint8_t* data = cache_.begin(0);
    HttpResult r;
    Patience patience;
    for (;;) {
        r = connection.open(url_);
        if (r.ok) r = connection.get(0, kBlock - 1, data, received, total);
        if (r.ok && received == std::min<uint64_t>(total, kBlock)) break;
        connection.close();  // what was not read of its answer is in the way
        const bool passing = r.ok || may_pass(r.status, r.error, r.cause());
        if (r.ok) {
            r.ok = false;
            r.step = "incomplete first block";
        }
        scePthreadMutexLock(&mutex_);
        if (!stop_) error_ = r;
        ++stats_.requests;
        // Redirects and whole answers are dealt with by the caller.
        if (r.status != 200 && r.status / 100 != 3) ++stats_.failures;
        scePthreadMutexUnlock(&mutex_);
        busy_ = is_busy(r.status);
        const uint32_t pause_ms = patience.failed(now_ms());
        const uint32_t wait = busy_ ? busy_pause_ms(r.retry_after) : pause_ms;
        if (stop_ || !passing || patience.failing_ms(now_ms()) + wait > opening_limit_ms(worked_before, r.status, gathers_)) {
            busy_ = false;
            cache_.finish(0, false);
            return false;
        }
        if (wait > 0)
            app::logf("remote file: HTTP %d, %s, %s 0x%08X, again in %u ms", r.status, cause_text(r.cause()), r.step,
                      static_cast<unsigned>(r.error), wait);
        pause(wait);
    }
    busy_ = false;
    cache_.set_file_size(total);
    cache_.finish(0, true);
    size_ = total;
    scePthreadMutexLock(&mutex_);
    ++stats_.requests;
    stats_.bytes = received;
    stats_.busy_ms = stats_.slowest_ms = r.milliseconds;
    scePthreadMutexUnlock(&mutex_);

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
        const uint32_t limit = gathers_ ? kGatheringMs : busy_ ? kBusyServerMs : error_.status == 0 ? kNoNetworkMs : kLostNetworkMs;
        if (lost_.failing_ms(now_ms()) > limit && now_ms() - waiting_since > limit) {
            failed_ = true;
            break;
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

void RemoteFile::pause(uint32_t ms) const {
    const uint64_t until = now_ms() + ms;
    while (!stop_ && now_ms() < until) sceKernelUsleep(50 * 1000);
}

void RemoteFile::run(RangeConnection& connection) {
    int attempts = 0;
    Patience patience;
    std::vector<uint8_t*> places;
    connection.open(url_);  // a failure shows in begin()
    scePthreadMutexLock(&mutex_);
    while (!stop_ && !failed_) {
        uint64_t block = 0;
        uint32_t count = 0;
        if ((busy_ && (probing_ || now_ms() < ask_at_ms_)) || (asking_ > 0 && now_ms() < calm_until_ms_) || !cache_.next(block, count)) {
            scePthreadCondTimedwait(&changed_, &mutex_, kPollUs);
            continue;
        }
        places.clear();
        while (places.size() < count) {
            uint8_t* place = cache_.begin(block + places.size());
            if (!place) break;
            places.push_back(place);
        }
        count = static_cast<uint32_t>(places.size());
        if (count == 0) {  // after a jump, until the others have noticed it
            scePthreadCondTimedwait(&changed_, &mutex_, kPollUs);
            continue;
        }
        const bool probe = busy_;
        if (probe) probing_ = true;
        ++asking_;
        const uint64_t first = block * kBlock, end = first + (count - 1) * uint64_t{kBlock} + cache_.length(block + count - 1);
        scePthreadMutexUnlock(&mutex_);

        uint64_t total = 0, received = 0, lost_ms = 0;
        HttpResult r = connection.begin(first, end - 1, total);
        bool ok = r.ok && total == size_, cut = false, dropped = false;
        const bool other_file = r.ok && !ok;
        scePthreadMutexLock(&mutex_);
        for (uint32_t i = 0; i < count; ++i) {
            const uint64_t b = block + i;
            if (ok && i > 0 && !cache_.wanted(b)) dropped = true;  // the reader has jumped away
            if (ok && !dropped) {
                const uint32_t want = cache_.length(b);
                uint32_t n = 0;
                scePthreadMutexUnlock(&mutex_);
                r = connection.read(places[i], want, n);
                scePthreadMutexLock(&mutex_);
                received += n;
                ok = r.ok && n == want;
                cut = r.ok && !ok;
                if (ok) {
                    lost_ms = std::max(lost_ms, lost_.failing_ms(now_ms()));
                    lost_.worked();
                    busy_ = false;
                }
            }
            cache_.finish(b, ok && !dropped);
            scePthreadCondBroadcast(&changed_);
        }
        if (probe) probing_ = false;
        --asking_;
        ++stats_.requests;
        stats_.bytes += received;
        stats_.busy_ms += r.milliseconds;
        if (r.milliseconds > stats_.slowest_ms) stats_.slowest_ms = r.milliseconds;
        // A lost network or a busy server: read() decides how long that may take.
        const bool passing = cut || (!other_file && may_pass(r.status, r.error, r.cause()));
        bool first_failure = false, give_up = false;
        uint32_t wait = 0;
        if (ok) {
            patience.worked();
            attempts = 0;
        } else if (!stop_) {
            ++stats_.failures;
            error_ = r;
            first_failure = !lost_.failing();
            lost_.failed(now_ms());
            wait = patience.failed(now_ms());
            if (is_busy(r.status)) {
                busy_ = true;
                ask_at_ms_ = now_ms() + busy_pause_ms(r.retry_after);
                calm_until_ms_ = ask_at_ms_ + kCalmMs;
                wait = 0;
            }
            // A server may allow fewer connections; the others go on.
            if (!passing && ++attempts == kAttempts) {
                give_up = true;
                failed_ = --running_ == 0;
            }
        }
        scePthreadMutexUnlock(&mutex_);
        connection.end();
        if (!ok || dropped) connection.close();  // broken, or something is left unread
        if (lost_ms >= 1000) app::logf("remote file: goes on after %lu ms", lost_ms);
        if (first_failure)
            app::logf("remote file: HTTP %d, %s, %s 0x%08X after %u ms, retry after %u s", r.status, cause_text(r.cause()),
                      r.step, static_cast<unsigned>(r.error), r.milliseconds, r.retry_after);
        if (!ok) pause(wait);
        if (!stop_ && !give_up && (!ok || dropped)) connection.open(url_);
        scePthreadMutexLock(&mutex_);
        if (give_up) break;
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
