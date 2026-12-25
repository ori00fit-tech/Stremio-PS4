#include "player/media_heap.h"

#include <algorithm>
#include <new>

namespace player {

// Blocks tile the whole heap in address order; each starts with this header.
struct alignas(MediaHeap::kUnit) MediaHeap::Block {
    static constexpr uint32_t kFree = 0x46524545, kUsed = 0x55534544;
    size_t size;  // including the header, multiple of kUnit
    Block* prev;
    uint32_t state;
};

MediaHeap::Block* MediaHeap::next(Block* b) const {
    uint8_t* p = reinterpret_cast<uint8_t*>(b) + b->size;
    return p < base_ + size_ ? reinterpret_cast<Block*>(p) : nullptr;
}

void MediaHeap::init(void* memory, size_t size) {
    base_ = static_cast<uint8_t*>(memory);
    size_ = size / kUnit * kUnit;
    used_ = peak_ = failures_ = 0;
    new (base_) Block{size_, nullptr, Block::kFree};
}

void* MediaHeap::allocate(size_t align, size_t size) {
    if (!base_ || (align & (align - 1)) != 0 || align > size_ || size > size_) {
        ++failures_;
        return nullptr;
    }
    align = std::max(align, kUnit);
    const size_t need = (std::max<size_t>(size, 1) + kUnit - 1) / kUnit * kUnit + kUnit;

    for (Block* b = reinterpret_cast<Block*>(base_); b; b = next(b)) {
        if (b->state != Block::kFree) continue;
        const uintptr_t start = reinterpret_cast<uintptr_t>(b);
        const uintptr_t payload = (start + kUnit + align - 1) & ~(uintptr_t{align} - 1);
        const size_t gap = payload - kUnit - start;
        if (gap + need > b->size) continue;

        if (gap > 0) {  // keep the space before the aligned payload as a free block
            auto* front = b;
            b = new (reinterpret_cast<void*>(start + gap))
                Block{front->size - gap, front, Block::kFree};
            front->size = gap;
            if (Block* after = next(b)) after->prev = b;
        }
        if (b->size > need) {
            auto* rest = new (reinterpret_cast<uint8_t*>(b) + need)
                Block{b->size - need, b, Block::kFree};
            b->size = need;
            if (Block* after = next(rest)) after->prev = rest;
        }
        b->state = Block::kUsed;
        used_ += b->size;
        peak_ = std::max(peak_, used_);
        return reinterpret_cast<void*>(payload);
    }
    ++failures_;
    return nullptr;
}

bool MediaHeap::release(void* p) {
    const uintptr_t address = reinterpret_cast<uintptr_t>(p);
    const uintptr_t base = reinterpret_cast<uintptr_t>(base_);
    if (address < base + kUnit || address >= base + size_ || (address - base) % kUnit != 0)
        return false;
    auto* b = reinterpret_cast<Block*>(address - kUnit);
    if (b->state != Block::kUsed) return false;
    used_ -= b->size;
    b->state = Block::kFree;

    if (Block* after = next(b); after && after->state == Block::kFree) {
        after->state = 0;
        b->size += after->size;
        if (Block* far = next(b)) far->prev = b;
    }
    if (Block* before = b->prev; before && before->state == Block::kFree) {
        b->state = 0;
        before->size += b->size;
        if (Block* far = next(before)) far->prev = before;
    }
    return true;
}

}  // namespace player
