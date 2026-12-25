// H.264 decoding through libSceVideodec2: compressed pictures in, NV12 out.
// Unlike AvPlayer it knows nothing about files, sound or time.
#pragma once

#include <orbis/libkernel.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace player {

class Videodec2 {
public:
    struct Frame {
        const uint8_t* data = nullptr;  // NV12, valid until release()
        int buffer = -1;
        uint64_t pts = 0;
        uint32_t width = 0, height = 0, pitch = 0;  // coded size; the second plane follows `height` rows
        bool damaged = false;
    };

    ~Videodec2() { close(); }

    // Loads the library and creates a decoder for up to 1920x1088. `stream` is
    // copied to memory the decoder can read. Returns 0 or the error code;
    // failed_step() names the call.
    int open(uint32_t profile, uint32_t level, const std::vector<uint8_t>& stream);
    void close();

    // Decodes the picture stored at `offset`. `frame.data` stays null while the
    // decoder has no picture ready. Pictures arrive in decoding order, not in
    // display order: see FrameOrder. Up to 17 may be held before release().
    int decode(size_t offset, size_t size, uint64_t pts, Frame& frame);
    // Returns the remaining pictures one by one, then a frame without data.
    int flush(Frame& frame);
    void release(const Frame& frame);

    const char* failed_step() const { return step_; }
    size_t memory_bytes() const { return memory_bytes_; }
    // Pictures whose timestamp came from the decoder itself. For the others the
    // n-th picture is taken to be the n-th input.
    uint32_t own_timestamps() const { return own_timestamps_; }

private:
    struct Memory {
        void* address = nullptr;
        off_t physical = 0;
        size_t size = 0;
    };
    int fail(const char* step, int code);
    int load();
    int allocate(size_t size, int type, Memory& memory);
    void unmap(Memory& memory);
    int run(const void* input, Frame& frame);

    const char* step_ = "";
    size_t memory_bytes_ = 0;
    void* queue_ = nullptr;
    void* decoder_ = nullptr;
    Memory stream_, compute_, cpu_, gpu_, shared_, frames_;

    // Output buffers. The decoder keeps an accepted one until it returns it.
    static constexpr int kBuffers = 24;
    size_t buffer_size_ = 0, buffer_stride_ = 0;
    bool busy_[kBuffers] = {};
    uint64_t returned_[kBuffers] = {};  // reuse the one returned longest ago
    uint64_t calls_ = 0;
    std::deque<uint64_t> inputs_;  // timestamps of the pictures inside the decoder
    uint32_t own_timestamps_ = 0;
    bool info_logged_ = false;
};

}  // namespace player
