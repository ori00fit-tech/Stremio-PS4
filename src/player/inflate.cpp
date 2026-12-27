#include "player/inflate.h"

namespace player {
namespace {

// RFC 1951. Reads zeros behind the end; `bad` tells.
struct Bits {
    const uint8_t* data;
    size_t size, at = 0;
    uint32_t held = 0;
    int count = 0;
    bool bad = false;

    uint32_t get(int n) {
        while (count < n) {
            if (at >= size) bad = true;
            held |= static_cast<uint32_t>(bad ? 0 : data[at++]) << count;
            count += 8;
        }
        const uint32_t v = held & ((1u << n) - 1);
        held >>= n;
        count -= n;
        return v;
    }
};

struct Codes {
    uint16_t count[16] = {}, symbol[288] = {};

    // False when there are more codes than their lengths allow.
    bool set(const uint8_t* lengths, int n) {
        for (uint16_t& c : count) c = 0;
        for (int i = 0; i < n; ++i) ++count[lengths[i]];
        count[0] = 0;
        int left = 1;
        uint16_t from[16] = {};
        for (int i = 1; i < 16; ++i) {
            left = left * 2 - count[i];
            if (left < 0) return false;
            if (i < 15) from[i + 1] = static_cast<uint16_t>(from[i] + count[i]);
        }
        for (int i = 0; i < n; ++i)
            if (lengths[i]) symbol[from[lengths[i]]++] = static_cast<uint16_t>(i);
        return true;
    }
    int read(Bits& b) const {
        int code = 0, first = 0, index = 0;
        for (int length = 1; length < 16; ++length) {
            code |= static_cast<int>(b.get(1));
            if (code - count[length] < first) return symbol[index + code - first];
            index += count[length];
            first = (first + count[length]) * 2;
            code *= 2;
        }
        b.bad = true;
        return 0;
    }
};

bool read_codes(Bits& b, Codes& letters, Codes& distances) {
    static constexpr uint8_t kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    const int n = static_cast<int>(b.get(5)) + 257, d = static_cast<int>(b.get(5)) + 1, c = static_cast<int>(b.get(4)) + 4;
    if (n > 286 || d > 30) return false;
    uint8_t lengths[320] = {};
    for (int i = 0; i < c; ++i) lengths[kOrder[i]] = static_cast<uint8_t>(b.get(3));
    Codes codes;
    if (!codes.set(lengths, 19)) return false;
    for (int i = 0; i < n + d;) {
        const int symbol = codes.read(b);
        if (b.bad) return false;
        if (symbol < 16) {
            lengths[i++] = static_cast<uint8_t>(symbol);
            continue;
        }
        if (symbol == 16 && i == 0) return false;
        const uint8_t value = symbol == 16 ? lengths[i - 1] : 0;
        int repeat = static_cast<int>(symbol == 16 ? 3 + b.get(2) : symbol == 17 ? 3 + b.get(3) : 11 + b.get(7));
        if (i + repeat > n + d) return false;
        while (repeat-- > 0) lengths[i++] = value;
    }
    return letters.set(lengths, n) && distances.set(lengths + n, d);
}

bool unpack_block(Bits& b, const Codes& letters, const Codes& distances, std::vector<uint8_t>& out, size_t most) {
    static constexpr uint16_t kLength[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83,
                                             99, 115, 131, 163, 195, 227, 258};
    static constexpr uint8_t kLengthBits[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr uint16_t kDistance[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769,
                                               1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    for (;;) {
        const int symbol = letters.read(b);
        if (b.bad) return false;
        if (symbol == 256) return true;
        if (symbol < 256) {
            if (out.size() >= most) return false;
            out.push_back(static_cast<uint8_t>(symbol));
            continue;
        }
        if (symbol > 285) return false;
        size_t length = kLength[symbol - 257] + b.get(kLengthBits[symbol - 257]);
        const int d = distances.read(b);
        if (b.bad || d > 29) return false;
        const size_t distance = kDistance[d] + b.get(d < 4 ? 0 : d / 2 - 1);
        if (b.bad || distance > out.size() || out.size() + length > most) return false;
        while (length-- > 0) out.push_back(out[out.size() - distance]);
    }
}

}  // namespace

bool zlib_unpack(const uint8_t* data, size_t size, std::vector<uint8_t>& out, size_t most) {
    out.clear();
    if (size < 6 || (data[0] & 0x0F) != 8 || (data[1] & 0x20) || (data[0] << 8 | data[1]) % 31 != 0) return false;
    Bits b{data + 2, size - 2};
    bool last = false;
    while (!last) {
        last = b.get(1) != 0;
        const uint32_t kind = b.get(2);
        if (kind == 0) {
            b.held = 0, b.count = 0;
            const uint32_t length = b.get(16), check = b.get(16);
            if (b.bad || (length ^ check) != 0xFFFF || length > b.size - b.at || out.size() + length > most) return false;
            out.insert(out.end(), b.data + b.at, b.data + b.at + length);
            b.at += length;
            continue;
        }
        Codes letters, distances;
        if (kind == 1) {
            uint8_t lengths[288];
            for (int i = 0; i < 288; ++i) lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            letters.set(lengths, 288);
            for (int i = 0; i < 30; ++i) lengths[i] = 5;
            distances.set(lengths, 30);
        } else if (kind == 3 || !read_codes(b, letters, distances)) {
            return false;
        }
        if (!unpack_block(b, letters, distances, out, most)) return false;
    }
    b.held = 0, b.count = 0;
    uint32_t sum = 0;
    for (int i = 0; i < 4; ++i) sum = sum << 8 | b.get(8);
    uint32_t low = 1, high = 0;
    for (const uint8_t v : out) low = (low + v) % 65521, high = (high + low) % 65521;
    return !b.bad && sum == (high << 16 | low);
}

}  // namespace player
