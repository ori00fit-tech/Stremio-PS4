#include "player/timing.h"

#include <algorithm>
#include <cstdlib>

namespace player {
namespace {
constexpr size_t kFewest = 100;
constexpr int64_t kStep = 200 * 1000, kFarthest = 120 * 1000 * 1000ll;  // microseconds
constexpr int kPlaces = static_cast<int>(2 * kFarthest / kStep) + 1;
// Real files: 0.43 and more when they belong together, 0.21 at most by chance.
constexpr double kEnough = 0.42, kAboveOthers = 1.7;
constexpr double kScales[] = {1, 25 / 23.976, 23.976 / 25, 24 / 23.976, 23.976 / 24, 25.0 / 24, 24.0 / 25};

std::vector<int64_t> starts(const std::vector<Cue>& cues) {
    std::vector<int64_t> out;
    for (const Cue& c : cues)
        if (!c.text.empty()) out.push_back(c.start_us);
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

// Calls `with(difference)` for all pairs that are near enough.
template <typename With>
void pairs(const std::vector<int64_t>& a, const std::vector<int64_t>& b, double scale, With with) {
    size_t from = 0;
    for (const int64_t start : a) {
        const auto at = static_cast<int64_t>(static_cast<double>(start) * scale);
        while (from < b.size() && b[from] < at - kFarthest) ++from;
        for (size_t i = from; i < b.size() && b[i] <= at + kFarthest; ++i) with(b[i] - at);
    }
}
}  // namespace

Timing compare_times(const std::vector<Cue>& cues, const std::vector<Cue>& reference) {
    Timing best;
    const auto a = starts(cues), b = starts(reference);
    if (a.size() < kFewest || b.size() < kFewest) return best;
    best.compared = true;
    int others = 0, most = 0;
    for (const double scale : kScales) {
        std::vector<int> counts(kPlaces + 2);  // one more at each end
        pairs(a, b, scale, [&](int64_t d) { ++counts[static_cast<size_t>((d + kFarthest + kStep / 2) / kStep) + 1]; });
        const auto around = [&](int i) { return counts[static_cast<size_t>(i - 1)] + counts[static_cast<size_t>(i)] + counts[static_cast<size_t>(i + 1)]; };
        int top = 1, next = 0;
        for (int i = 1; i <= kPlaces; ++i)
            if (around(i) > around(top)) top = i;
        for (int i = 1; i <= kPlaces; ++i)
            if (std::abs(i - top) > 5) next = std::max(next, around(i));
        if (around(top) <= most) continue;
        most = around(top), others = next;
        best.scale = scale, best.shift_us = (top - 1) * kStep - kFarthest;
    }
    best.share = std::min(1.0, static_cast<double>(most) / static_cast<double>(std::min(a.size(), b.size())));
    best.fits = best.share >= kEnough && most >= others * kAboveOthers;
    int64_t sum = 0, count = 0;
    pairs(a, b, best.scale, [&](int64_t d) {
        if (std::llabs(d - best.shift_us) <= kStep * 3 / 2) sum += d, ++count;
    });
    if (count > 0) best.shift_us = sum / count;
    return best;
}

void change_times(std::vector<Cue>& cues, const Timing& t) {
    if (!t.changes()) return;
    for (Cue& c : cues) {
        c.start_us = static_cast<int64_t>(static_cast<double>(c.start_us) * t.scale) + t.shift_us;
        c.end_us = static_cast<int64_t>(static_cast<double>(c.end_us) * t.scale) + t.shift_us;
    }
}

}  // namespace player
