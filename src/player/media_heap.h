// First-fit allocator over one fixed memory block.
//
// sceAvPlayer calls its allocator from its own threads and needs memory the
// GPU can see, so it gets a dedicated heap instead of malloc. Not thread-safe:
// the owner serialises calls.
#pragma once

#include <cstddef>
#include <cstdint>

namespace player {

class MediaHeap {
public:
    // `memory` must be aligned to kUnit.
    void init(void* memory, size_t size);
    // `align` must be a power of two (0 means default).
    void* allocate(size_t align, size_t size);
    // Returns false when `p` is not a live allocation of this heap.
    bool release(void* p);

    size_t used() const { return used_; }
    size_t peak() const { return peak_; }
    size_t failures() const { return failures_; }

    static constexpr size_t kUnit = 64;

private:
    struct Block;
    Block* next(Block* b) const;

    uint8_t* base_ = nullptr;
    size_t size_ = 0;
    size_t used_ = 0, peak_ = 0, failures_ = 0;
};

}  // namespace player
