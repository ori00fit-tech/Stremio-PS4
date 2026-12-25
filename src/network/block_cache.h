// Keeps recently read and upcoming parts of a remote file in memory.
// Platform independent and not thread-safe: the owner serialises calls.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace network {

class BlockCache {
public:
    BlockCache(uint32_t block_size, uint32_t slots, uint32_t read_ahead);

    void set_file_size(uint64_t size) { file_size_ = size; }
    uint64_t file_size() const { return file_size_; }
    uint32_t block_size() const { return block_size_; }
    // Bytes `block` holds, less than block_size() at the end of the file.
    uint32_t length(uint64_t block) const;

    // Reader. Copies up to `size` bytes from the block that contains `position`.
    // Returns 0 when it is not in memory, and asks for it to be fetched first.
    uint32_t read(uint64_t position, uint8_t* out, uint32_t size);

    // Fetcher. The next blocks worth fetching with one request, `count` from `block` on,
    // or false when there are none. Servers count requests, so these are as long as
    // possible: single blocks at the far end wait until there are more of them.
    bool next(uint64_t& block, uint32_t& count) const;
    // Whether a reader may still need `block` soon.
    bool wanted(uint64_t block) const;
    // Memory to fetch `block` into; readers do not touch it until finish(). Null when
    // every place is being filled.
    uint8_t* begin(uint64_t block);
    void finish(uint64_t block, bool ok);

private:
    enum class State { Empty, Loading, Ready };
    struct Slot {
        State state = State::Empty;
        uint64_t block = 0, used = 0;
    };
    const Slot* find(uint64_t block) const;

    // How far to read ahead grows while the reader goes on and starts again after a
    // jump: containers are opened with a few reads far apart.
    uint32_t block_size_, read_ahead_, ahead_;
    uint64_t file_size_ = 0, position_ = 0, demand_ = 0, tick_ = 0;
    std::vector<Slot> slots_;
    std::vector<uint8_t> data_;
};

struct ContentRange {
    uint64_t first = 0, last = 0, total = 0;
};
// Reads "Content-Range: bytes 0-9/1234" in raw response headers. False when it is
// absent or makes no sense, or when the total is unknown ("*").
bool parse_content_range(const char* headers, size_t size, ContentRange& range);

}  // namespace network
