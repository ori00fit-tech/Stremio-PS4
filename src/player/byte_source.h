// A file the player reads through us instead of opening it itself.
#pragma once

#include <cstdint>

namespace player {

class ByteSource {
public:
    virtual ~ByteSource() = default;
    virtual uint64_t size() const = 0;
    // Called on the media library's threads. May wait. Returns the number of
    // bytes read, less than `size` only at the end, or a negative value.
    virtual int32_t read(uint64_t position, uint8_t* out, uint32_t size) = 0;
    // Makes current and future reads fail quickly, so the player can stop.
    virtual void cancel() = 0;
};

}  // namespace player
