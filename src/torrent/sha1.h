#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace torrent {
using Hash = std::array<uint8_t, 20>;
Hash sha1(const void* data, size_t size);

// The same in portions. All but the last are a multiple of 64 bytes long.
class Sha1 {
public:
    void add(const void* data, size_t size);
    Hash result() const;

private:
    uint32_t h_[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    uint64_t size_ = 0;
    uint8_t rest_[64] = {};  // of the last portion
};
}  // namespace torrent
