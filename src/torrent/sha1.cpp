#include "torrent/sha1.h"

#include <cstring>

namespace torrent {
namespace {
uint32_t turn(uint32_t x, int n) { return x << n | x >> (32 - n); }

void add_block(uint32_t (&h)[5], const uint8_t* p) {
    uint32_t w[80];
    for (int i = 0; i < 16; ++i, p += 4) w[i] = uint32_t{p[0]} << 24 | uint32_t{p[1]} << 16 | uint32_t{p[2]} << 8 | p[3];
    for (int i = 16; i < 80; ++i) w[i] = turn(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
    const auto round = [&](uint32_t f, uint32_t k, int i) {
        const uint32_t t = turn(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = turn(b, 30);
        b = a;
        a = t;
    };
    int i = 0;
    for (; i < 20; ++i) round((b & c) | (~b & d), 0x5A827999, i);
    for (; i < 40; ++i) round(b ^ c ^ d, 0x6ED9EBA1, i);
    for (; i < 60; ++i) round((b & c) | (b & d) | (c & d), 0x8F1BBCDC, i);
    for (; i < 80; ++i) round(b ^ c ^ d, 0xCA62C1D6, i);
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
}
}  // namespace

void Sha1::add(const void* data, size_t size) {
    const auto* p = static_cast<const uint8_t*>(data);
    size_ += size;
    for (; size >= 64; size -= 64, p += 64) add_block(h_, p);
    if (size) std::memcpy(rest_, p, size);
}

Hash Sha1::result() const {
    uint32_t h[5];
    std::memcpy(h, h_, sizeof h);
    const size_t left = size_ % 64;
    uint8_t end[128] = {};
    std::memcpy(end, rest_, left);
    end[left] = 0x80;
    const size_t length = left < 56 ? 64 : 128;
    const uint64_t bits = size_ * 8;
    for (size_t i = 0; i < 8; ++i) end[length - 1 - i] = static_cast<uint8_t>(bits >> (8 * i));
    for (size_t at = 0; at < length; at += 64) add_block(h, end + at);
    Hash out;
    for (size_t i = 0; i < 20; ++i) out[i] = static_cast<uint8_t>(h[i / 4] >> (24 - 8 * (i % 4)));
    return out;
}

Hash sha1(const void* data, size_t size) {
    Sha1 sum;
    sum.add(data, size);
    return sum.result();
}

}  // namespace torrent
