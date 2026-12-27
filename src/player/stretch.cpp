#include "player/stretch.h"

#include <algorithm>
#include <cstring>

namespace player {
namespace {
constexpr int kSpeeds[] = {50, 75, 100, 125, 150, 175, 200};
constexpr int kSpeedCount = sizeof kSpeeds / sizeof *kSpeeds;
}  // namespace

int next_speed(int now, int step) {
    int at = 0;
    while (at + 1 < kSpeedCount && kSpeeds[at] < now) ++at;
    return kSpeeds[std::clamp(at + step, 0, kSpeedCount - 1)];
}

void Stretch::reset() {
    size_ = next_ = 0;
    at_ = 0;
}

size_t Stretch::missing(int percent) const {
    const size_t needed = percent == kNormalSpeed ? next_ + kStep
                                                  : std::max(static_cast<size_t>(at_) + kSearch + kStep + 1, next_ + kJoin);
    return needed > size_ ? needed - size_ : 0;
}

void Stretch::add(const int16_t* samples, size_t count) {
    count = std::min(count, kRoom - size_);
    int16_t* const to = samples_ + size_ * 2;
    if (samples) std::memcpy(to, samples, count * 2 * sizeof *to);
    else std::memset(to, 0, count * 2 * sizeof *to);
    for (size_t i = 0; i < count; ++i) mono_[size_ + i] = static_cast<float>(to[i * 2] + to[i * 2 + 1]);
    size_ += count;
}

// The place in [from, to] whose sound is most like what would come next.
size_t Stretch::find_fit(size_t from, size_t to) const {
    const float* const model = mono_ + next_;
    const auto likeness = [&](size_t place, int every) {
        const float* const p = mono_ + place;
        float same = 0, energy = 1;
        for (int i = 0; i < kJoin; i += every) {
            same += model[i] * p[i];
            energy += p[i] * p[i];
        }
        // The square of the usual measure, with its sign: no square roots.
        return same * (same < 0 ? -same : same) / energy;
    };
    const auto middle = static_cast<size_t>(at_);
    size_t best = std::clamp(middle, from, to);
    float most = likeness(best, 2);
    for (size_t place = from; place <= to; place += 2)
        if (const float l = likeness(place, 2); l > most) most = l, best = place;
    const size_t first = std::max(from, best - std::min<size_t>(best, 1)), last = std::min(to, best + 1);
    most = likeness(best, 1);
    for (size_t place = first; place <= last; ++place)
        if (const float l = likeness(place, 1); l > most) most = l, best = place;
    return best;
}

void Stretch::step(int percent, int16_t* out) {
    size_t place = next_;
    if (percent == kNormalSpeed) {
        at_ = static_cast<double>(next_);
    } else {
        const auto middle = static_cast<size_t>(at_);
        place = find_fit(middle > kSearch ? middle - kSearch : 0, middle + kSearch);
    }
    const int16_t* const piece = samples_ + place * 2;
    std::memcpy(out, piece, kStep * 2 * sizeof *out);
    if (place != next_) {
        const int16_t* const before = samples_ + next_ * 2;
        for (int i = 0; i < kJoin; ++i)
            for (int c = 0; c < 2; ++c) {
                const int k = i * 2 + c;
                out[k] = static_cast<int16_t>((before[k] * (kJoin - i) + piece[k] * i) / kJoin);
            }
    }
    next_ = place + kStep;
    at_ = percent == kNormalSpeed ? static_cast<double>(next_) : at_ + kStep * percent / 100.0;
    // Forget what no later piece can begin with.
    const double back = at_ - kSearch;
    const size_t old = std::min({back > 0 ? static_cast<size_t>(back) : 0, next_, size_});
    std::memmove(samples_, samples_ + old * 2, (size_ - old) * 2 * sizeof *samples_);
    std::memmove(mono_, mono_ + old, (size_ - old) * sizeof *mono_);
    size_ -= old;
    next_ -= old;
    at_ -= static_cast<double>(old);
}

}  // namespace player
