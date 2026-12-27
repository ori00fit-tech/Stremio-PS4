#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace torrent {
using Hash = std::array<uint8_t, 20>;
Hash sha1(const void* data, size_t size);
}  // namespace torrent
