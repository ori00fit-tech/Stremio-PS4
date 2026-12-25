#include "network/block_cache.h"

#include <algorithm>
#include <cstring>
#include <string>

namespace network {

BlockCache::BlockCache(uint32_t block_size, uint32_t slots, uint32_t read_ahead)
    : block_size_(block_size),
      read_ahead_(std::min(read_ahead, slots - 2)),  // the block being read, one to replace
      slots_(slots),
      data_(size_t{block_size} * slots) {}

uint32_t BlockCache::length(uint64_t block) const {
    const uint64_t start = block * block_size_;
    return start >= file_size_
               ? 0
               : static_cast<uint32_t>(std::min<uint64_t>(block_size_, file_size_ - start));
}

const BlockCache::Slot* BlockCache::find(uint64_t block) const {
    for (const Slot& s : slots_)
        if (s.state != State::Empty && s.block == block) return &s;
    return nullptr;
}

bool BlockCache::wanted(uint64_t block) const {
    return block == demand_ || (block >= position_ && block <= position_ + read_ahead_);
}

uint32_t BlockCache::read(uint64_t position, uint8_t* out, uint32_t size) {
    if (position >= file_size_) return 0;
    const uint64_t block = position / block_size_;
    auto* slot = const_cast<Slot*>(find(block));
    position_ = demand_ = block;
    if (!slot || slot->state != State::Ready) return 0;
    slot->used = ++tick_;
    const uint32_t offset = static_cast<uint32_t>(position % block_size_);
    const uint32_t n = std::min(size, length(block) - offset);
    std::memcpy(out, &data_[static_cast<size_t>(slot - slots_.data()) * block_size_ + offset], n);
    return n;
}

bool BlockCache::next(uint64_t& block) const {
    if (!find(demand_)) {
        block = demand_;
        return true;
    }
    for (uint64_t b = position_; b <= position_ + read_ahead_; ++b)
        if (length(b) > 0 && !find(b)) {
            block = b;
            return true;
        }
    return false;
}

uint8_t* BlockCache::begin(uint64_t block) {
    Slot* best = nullptr;
    const auto rank = [&](const Slot& s) {  // lower is replaced first
        return s.state == State::Empty ? 0 : wanted(s.block) ? 2 : 1;
    };
    for (Slot& s : slots_) {
        if (s.state == State::Loading) continue;
        if (!best || rank(s) < rank(*best) || (rank(s) == rank(*best) && s.used < best->used))
            best = &s;
    }
    if (!best) return nullptr;
    *best = {State::Loading, block, ++tick_};
    return &data_[static_cast<size_t>(best - slots_.data()) * block_size_];
}

void BlockCache::finish(uint64_t block, bool ok) {
    if (auto* slot = const_cast<Slot*>(find(block)))
        slot->state = ok ? State::Ready : State::Empty;
}

bool parse_content_range(const char* headers, size_t size, uint64_t& total) {
    std::string text(headers, size);
    for (char& c : text)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    size_t at = text.compare(0, 14, "content-range:") == 0 ? 0 : text.find("\ncontent-range:");
    if (at == std::string::npos) return false;
    const size_t end = text.find('\n', at + 1);
    at = text.find('/', at);
    if (at == std::string::npos || at > end) return false;
    uint64_t value = 0;
    size_t digits = 0;
    for (++at; at < text.size() && text[at] >= '0' && text[at] <= '9' && digits < 19; ++at, ++digits)
        value = value * 10 + static_cast<uint64_t>(text[at] - '0');
    if (digits == 0) return false;
    total = value;
    return true;
}

}  // namespace network
