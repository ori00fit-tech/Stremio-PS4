#include "player/frame_order.h"

namespace player {

void FrameOrder::add(uint64_t pts, int id) {
    const auto it = waiting_.find(pts);
    if (it != waiting_.end()) waiting_.erase(it);
    ready_.insert({pts, id});
}

bool FrameOrder::next(int& id, bool end) {
    if (ready_.empty()) return false;
    const auto first = ready_.begin();
    if (end || ready_.size() > kLookAhead) {
        // Whatever is still awaited before this one was lost.
        waiting_.erase(waiting_.begin(), waiting_.lower_bound(first->first));
    } else if (!waiting_.empty() && *waiting_.begin() < first->first) {
        return false;
    }
    id = first->second;
    ready_.erase(first);
    return true;
}

}  // namespace player
