#include "network/block_cache.h"

#include <algorithm>
#include <cstring>
#include <string>

namespace network {
namespace {
constexpr uint32_t kFirstAhead = 4, kLongestRun = 8;
}

BlockCache::BlockCache(uint32_t block_size, uint32_t slots, uint32_t read_ahead)
    : block_size_(block_size),
      read_ahead_(std::min(read_ahead, slots - 2)),  // the block being read, one to replace
      ahead_(std::min(read_ahead_, kFirstAhead)),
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
    if (block > position_ + ahead_ + 1 || block + kFirstAhead < position_) ahead_ = std::min(read_ahead_, kFirstAhead);
    else if (block > position_) ahead_ = std::min(read_ahead_, ahead_ * 2);
    position_ = demand_ = block;
    if (!slot || slot->state != State::Ready) return 0;
    slot->used = ++tick_;
    const uint32_t offset = static_cast<uint32_t>(position % block_size_);
    const uint32_t n = std::min(size, length(block) - offset);
    std::memcpy(out, &data_[static_cast<size_t>(slot - slots_.data()) * block_size_ + offset], n);
    return n;
}

bool BlockCache::next(uint64_t& block, uint32_t& count) const {
    const uint32_t longest = std::clamp(ahead_ / 2, 1u, kLongestRun);
    const uint64_t end = position_ + ahead_;
    for (uint64_t b = position_; b <= end; ++b) {  // demand_ is the same block
        if (length(b) == 0) return false;
        if (find(b)) continue;
        block = b;
        for (count = 1; count < longest && b + count <= end && length(b + count) > 0 && !find(b + count);) ++count;
        // Far away a short run may grow, unless the file ends there.
        return count == longest || b <= position_ + ahead_ / 2 || length(b + count) == 0;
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

bool parse_content_range(const char* headers, size_t size, ContentRange& range) {
    std::string text(headers, size);
    for (char& c : text)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    static const std::string name = "content-range:";
    size_t at = text.compare(0, name.size(), name) == 0 ? 0 : text.find("\n" + name);
    if (at == std::string::npos) return false;
    at = text.find(':', at) + 1;
    const auto skip = [&](const char* what) {
        while (at < text.size() && text[at] == ' ') ++at;
        const size_t n = std::strlen(what);
        if (text.compare(at, n, what) != 0) return false;
        at += n;
        return true;
    };
    const auto number = [&](uint64_t& value) {
        value = 0;
        size_t digits = 0;
        for (; at < text.size() && text[at] >= '0' && text[at] <= '9'; ++at, ++digits)
            if (digits < 19) value = value * 10 + static_cast<uint64_t>(text[at] - '0');
        return digits > 0 && digits <= 19;  // more may not fit
    };
    ContentRange r;
    if (!skip("bytes") || !skip("") || !number(r.first) || !skip("-") || !number(r.last) || !skip("/") ||
        !number(r.total) || r.first > r.last || r.last >= r.total)
        return false;
    range = r;
    return true;
}

}  // namespace network
