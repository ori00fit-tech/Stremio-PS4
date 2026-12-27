#include "server/pretend_swarm.h"

#include <algorithm>

namespace server {
namespace {
constexpr uint32_t kBlock = 16 * 1024;  // as in BitTorrent
}

bool PretendSwarm::start() {
    stopped_ = false;
    int running = 0;
    for (auto& p : peers_) running += p.start("peer", 64 * 1024, [this] { peer(); });
    return running > 0;
}

void PretendSwarm::stop() {
    stopped_ = true;
    for (auto& p : peers_) p.join();
}

void PretendSwarm::cut(uint32_t after_ms, uint32_t length_ms) {
    const uint64_t from = platform::now_us() + uint64_t{after_ms} * 1000;
    cut_until_us_ = from + uint64_t{length_ms} * 1000;
    cut_from_us_ = from;
}

bool PretendSwarm::hold() {
    const uint64_t start = platform::now_us();
    while (!stopped_) {
        const uint64_t now = platform::now_us(), from = cut_from_us_;
        if (from == 0 || now < from || now >= cut_until_us_) {
            const auto held = static_cast<uint32_t>((now - start) / 1000);
            if (held > held_up_ms_) held_up_ms_ = held;
            return true;
        }
        platform::sleep_us(10 * 1000);
    }
    return false;
}

void PretendSwarm::pace(uint32_t bytes) {
    if (manners_.bytes_a_second == 0) return;
    uint64_t at = 0;
    {
        const platform::Lock lock(mutex_);
        const uint64_t now = platform::now_us();
        free_at_us_ = std::max(free_at_us_, now) + uint64_t{bytes} * 1000000 / manners_.bytes_a_second;
        at = free_at_us_;
    }
    for (uint64_t now; !stopped_ && (now = platform::now_us()) < at;) platform::sleep_us(static_cast<uint32_t>(std::min<uint64_t>(at - now, 20 * 1000)));
}

void PretendSwarm::peer() {
    while (!stopped_) {
        PieceBuffer::Job job;
        if (!buffer_.take(job, 200)) {
            if (buffer_.cancelled()) return;
            continue;
        }
        bool good = true;
        for (uint32_t waited = 0; waited < manners_.delay_ms && !stopped_; waited += 10) platform::sleep_us(10 * 1000);
        for (uint32_t done = 0; good && done < job.size;) {
            const uint32_t n = std::min(kBlock, job.size - done);
            pace(n);
            good = hold() && !stopped_ && buffer_.wanted(job) &&
                   file_.read(job.piece * piece_size_ + done, job.place + done, n) == static_cast<int32_t>(n);
            done += n;
        }
        if (good && manners_.spoil_every && ++given_ % manners_.spoil_every == 0) {
            job.place[job.size / 2] ^= 0xFF;  // a checksum would tell
            good = false;
        }
        buffer_.finish(job, good);
    }
}

}  // namespace server
