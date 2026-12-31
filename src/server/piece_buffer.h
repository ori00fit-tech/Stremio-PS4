// The part of a film that is in memory while it comes in pieces, in any order. Several
// readers wait here for what they need; suppliers ask what to fetch next. The memory is
// taken once and never grows.
#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "platform/threads.h"
#include "player/byte_source.h"

namespace server {

class PieceBuffer : public player::ByteSource {
public:
    // A piece to fill. `place` belongs to the supplier until finish().
    struct Job {
        uint64_t piece = 0;
        uint8_t* place = nullptr;
        uint32_t size = 0;  // the last piece of a film may be shorter
    };
    struct Stats {
        uint32_t fetched = 0, spoiled = 0, unwanted = 0;  // pieces
        uint32_t held = 0, places = 0;                    // pieces in memory now, and at most
        uint32_t waits = 0, longest_wait_ms = 0;          // of readers
    };

    // `places`: how many pieces fit into memory, at least 4.
    // Without good() nothing else may be used.
    PieceBuffer(uint64_t size, uint32_t piece_size, uint32_t places);
    bool good() const { return data_ != nullptr; }

    // Nothing from this position on is fetched in advance. Before anything else.
    void end_at(uint64_t position) { end_ = (position + piece_size_ - 1) / piece_size_; }

    // Will soon be read, though nobody has asked yet: it comes after what is read on, but
    // before anybody waits for it. Forgotten if that turns out wrong.
    void expect(uint64_t position, uint64_t size);

    // Readers, on any thread.
    uint64_t size() const override { return size_; }
    int32_t read(uint64_t position, uint8_t* out, uint32_t size) override { return read_soon(position, out, size, 0); }
    int32_t read_soon(uint64_t position, uint8_t* out, uint32_t size, uint32_t most_ms) override;  // 0: no limit
    void cancel() override;

    // Suppliers, on any thread. The most urgent piece; waits up to `wait_ms` for one.
    // False when there is none now. finish() is due for each.
    bool take(Job& job, uint32_t wait_ms);
    // Only one that somebody waits for now. Does not wait.
    bool take_awaited(Job& job);
    // Only one that is needed sooner than `order`. Does not wait.
    bool take_before(Job& job, uint64_t order);
    // Whether to go on. Not after a jump, while somebody waits for a piece that nobody fetches.
    bool wanted(const Job& job) const;
    bool urgent(const Job& job) const;  // somebody waits for it now
    // Smaller: needed sooner. What a jump left behind comes last.
    uint64_t order(const Job& job) const;
    // `good`: complete and what it should be. Otherwise it is fetched again.
    void finish(const Job& job, bool good);
    bool cancelled() const;

    Stats stats() const;

private:
    enum class State : uint8_t { Empty, Loading, Ready };
    struct Place {
        State state = State::Empty;
        uint64_t piece = 0, used = 0;
    };
    // Where somebody reads on. Containers are read at two or three places at a time.
    struct Head {
        uint64_t next = 0;  // position
        uint64_t used = 0;  // 0: free
        uint32_t ahead = 1; // pieces worth having, more the longer it goes on
    };
    static constexpr int kHeads = 3;

    // All of these with the lock.
    int find(uint64_t piece) const;
    void move_head(uint64_t position, uint32_t size, uint32_t rest);
    const Head& main_head() const;
    bool in_reach(uint64_t piece) const;
    uint64_t order_of(uint64_t piece) const;
    bool awaited(uint64_t piece) const;
    int place_for(bool urgent) const;
    bool choose(uint64_t& piece, int& place, bool only_awaited = false) const;
    void load(uint64_t piece, int place, Job& job);
    uint32_t length(uint64_t piece) const;

    const uint64_t size_, pieces_;
    const uint32_t piece_size_;
    uint64_t end_;  // piece
    std::unordered_map<uint64_t, int> index_;  // of the places that are not empty
    mutable platform::Mutex mutex_{"pieces"};
    platform::Condition arrived_{"piece arrived"}, needed_{"piece needed"};
    bool cancelled_ = false;
    uint64_t tick_ = 0;
    Head heads_[kHeads];
    std::vector<uint64_t> awaited_;  // pieces, one for each reader that waits
    std::vector<uint64_t> expected_; // pieces
    std::vector<Place> places_;
    const std::unique_ptr<uint8_t[]> data_;  // null: there was not enough memory
    Stats stats_;
};

}  // namespace server
