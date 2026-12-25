// Puts decoded pictures into display order. Platform independent.
#pragma once

#include <cstddef>
#include <cstdint>
#include <set>
#include <utility>

namespace player {

// A decoder returns pictures in the order it decodes them; pictures that refer to
// later ones (B-frames) then come too late. The timestamps of the compressed
// pictures ahead tell when nothing earlier can still arrive.
class FrameOrder {
public:
    // H.264 never needs more pictures than this to restore the order.
    static constexpr size_t kLookAhead = 16;

    // A compressed picture that will be decoded, at least kLookAhead ahead of the
    // decoder (or up to the end of the stream).
    void announce(uint64_t pts) { waiting_.insert(pts); }
    // A decoded picture; `id` is the caller's.
    void add(uint64_t pts, int id);
    // The next picture to show, or false when an earlier one is still missing.
    // With `end` set nothing more will come, so nothing is waited for.
    bool next(int& id, bool end = false);
    size_t held() const { return ready_.size(); }

private:
    std::multiset<uint64_t> waiting_;                // announced, not decoded yet
    std::multiset<std::pair<uint64_t, int>> ready_;  // decoded, not shown yet
};

}  // namespace player
