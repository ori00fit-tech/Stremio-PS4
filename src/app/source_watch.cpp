#include "app/source_watch.h"

#include <algorithm>

namespace app {
namespace {
constexpr uint64_t kSecond = 1000 * 1000;
// Torrents that work showed a picture after 4 to 11 seconds on a PS4.
constexpr uint64_t kOpening = 20 * kSecond, kLongestOpening = 45 * kSecond;
constexpr double kHopeless = 100e3;  // bytes a second, when the film's need is not known
constexpr uint64_t kShortWait = kSecond, kWeakWait = 5 * kSecond, kLongestWait = 12 * kSecond;
constexpr uint64_t kWindow = 180 * kSecond;
constexpr size_t kWeakWaits = 2, kMostWaits = 3;
constexpr uint64_t kAfterJump = 15 * kSecond;
constexpr uint64_t kLittleMs = 4000, kShortFor = 5 * kSecond;  // usually 8 seconds are ahead
}  // namespace

void SourceWatch::jumped(uint64_t now_us) {
    patient_until_ = now_us + kAfterJump;
    waiting_since_ = short_since_ = kNever;
    counted_ = false;
}

SourceWatch::Verdict SourceWatch::at(const Moment& m) {
    const uint64_t now = m.now_us;
    if (began_ == kNever) began_ = now;
    if (!m.started) {
        const uint64_t took = now - began_;
        const bool slow = m.speed >= 0 && m.speed < (m.needed > 0 ? m.needed / 2 : kHopeless);
        return took >= kLongestOpening || (took >= kOpening && slow) ? Verdict::Bad : Verdict::Fine;
    }
    waits_.erase(std::remove_if(waits_.begin(), waits_.end(), [&](uint64_t at) { return now - at > kWindow; }), waits_.end());
    if (m.paused) {
        waiting_since_ = short_since_ = kNever;
        counted_ = false;
        return Verdict::Fine;
    }
    if (!m.waiting) waiting_since_ = kNever, counted_ = false;
    else if (waiting_since_ == kNever) waiting_since_ = now;
    if (now < patient_until_) {
        // Only a wait that goes on after that counts, from then on.
        if (m.waiting) waiting_since_ = now;
        return Verdict::Fine;
    }
    const uint64_t waited = waiting_since_ == kNever ? 0 : now - waiting_since_;
    if (waited >= kShortWait && !counted_) {
        counted_ = true;
        waits_.push_back(now);
    }
    const bool short_now = m.speed >= 0 && m.needed > 0 && m.speed < m.needed && m.ahead_ms < kLittleMs;
    if (!short_now) short_since_ = kNever;
    else if (short_since_ == kNever) short_since_ = now;
    if (waited >= kLongestWait || waits_.size() >= kMostWaits) return Verdict::Bad;
    if (waited >= kWeakWait || waits_.size() >= kWeakWaits || (short_since_ != kNever && now - short_since_ >= kShortFor)) return Verdict::Weak;
    return Verdict::Fine;
}

}  // namespace app
