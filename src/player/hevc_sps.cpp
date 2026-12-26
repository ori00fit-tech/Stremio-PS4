#include "player/hevc_sps.h"

#include <vector>

namespace player {
namespace {

constexpr int kUnspecified = 2, kSpsType = 33;

// Reads zeros behind the end; `bad` tells.
class Bits {
public:
    explicit Bits(std::vector<uint8_t> data) : data_(std::move(data)) {}
    uint32_t get(int count) {
        uint32_t v = 0;
        for (; count > 0; --count, ++at_) {
            if (at_ / 8 >= data_.size()) bad = true;
            v = v << 1 | (bad ? 0u : (data_[at_ / 8] >> (7 - at_ % 8)) & 1u);
        }
        return v;
    }
    bool flag() { return get(1) != 0; }
    void skip(int count) {
        for (; count > 0; count -= 8) get(count < 8 ? count : 8);
    }
    uint32_t number() {  // ue(v)
        int zeros = 0;
        while (!bad && !flag()) ++zeros;
        if (zeros > 31) bad = true;
        return bad ? 0 : (1u << zeros) - 1 + get(zeros);
    }
    void numbers(int count) {
        while (count-- > 0) number();
    }
    // For loops: what a sound stream never exceeds.
    int number_up_to(uint32_t most) {
        const uint32_t v = number();
        if (v > most) bad = true;
        return bad ? 0 : static_cast<int>(v);
    }
    bool bad = false;

private:
    std::vector<uint8_t> data_;
    size_t at_ = 0;
};

void skip_profile(Bits& b, int sub_layers) {
    b.skip(96);
    bool profile[8] = {}, level[8] = {};
    for (int i = 0; i < sub_layers; ++i) profile[i] = b.flag(), level[i] = b.flag();
    if (sub_layers > 0) b.skip(2 * (8 - sub_layers));
    for (int i = 0; i < sub_layers; ++i) b.skip((profile[i] ? 88 : 0) + (level[i] ? 8 : 0));
}

void skip_scaling_lists(Bits& b) {
    for (int size = 0; size < 4; ++size)
        for (int matrix = 0; matrix < 6; matrix += size == 3 ? 3 : 1) {
            if (!b.flag()) b.number();
            else b.numbers((size > 1 ? 1 : 0) + (size == 0 ? 16 : 64));
        }
}

// Pictures before and after the current one, nearest first.
struct PictureSet {
    std::vector<int> before, after;
};

PictureSet read_picture_set(Bits& b, const PictureSet* last) {
    PictureSet set;
    if (last && b.flag()) {  // told as a change of the last one
        const bool negative = b.flag();
        const int distance = b.number_up_to(32767) + 1, delta = negative ? -distance : distance;
        const size_t before = last->before.size(), after = last->after.size();
        std::vector<bool> use(before + after + 1);
        for (size_t i = 0; i < use.size(); ++i) use[i] = b.flag() || b.flag();
        const auto add = [&](int value, bool used, bool to_before) {
            if (used && (to_before ? value < 0 : value > 0)) (to_before ? set.before : set.after).push_back(value);
        };
        for (size_t i = after; i-- > 0;) add(last->after[i] + delta, use[before + i], true);
        add(delta, use[before + after], true);
        for (size_t i = 0; i < before; ++i) add(last->before[i] + delta, use[i], true);
        for (size_t i = before; i-- > 0;) add(last->before[i] + delta, use[i], false);
        add(delta, use[before + after], false);
        for (size_t i = 0; i < after; ++i) add(last->after[i] + delta, use[before + i], false);
        if (set.before.size() + set.after.size() > 16) b.bad = true;
        return set;
    }
    const int before = b.number_up_to(16), after = b.number_up_to(16);
    for (int i = 0, at = 0; i < before; ++i) set.before.push_back(at -= b.number_up_to(32767) + 1), b.flag();
    for (int i = 0, at = 0; i < after; ++i) set.after.push_back(at += b.number_up_to(32767) + 1), b.flag();
    return set;
}

int transfer_of(const uint8_t* nal, size_t size) {
    std::vector<uint8_t> plain;  // without the bytes that keep start codes out
    for (size_t i = 2; i < size; ++i) {
        if (i >= 4 && nal[i] == 3 && nal[i - 1] == 0 && nal[i - 2] == 0) continue;
        plain.push_back(nal[i]);
    }
    Bits b(std::move(plain));
    b.skip(4);
    const int sub_layers = static_cast<int>(b.get(3));
    b.skip(1);
    skip_profile(b, sub_layers);
    b.number();
    if (b.number() == 3) b.skip(1);
    b.numbers(2);  // size
    if (b.flag()) b.numbers(4);
    b.numbers(2);  // depth
    const int order_bits = b.number_up_to(12) + 4;
    b.numbers(b.flag() ? 3 * (sub_layers + 1) : 3);
    b.numbers(6);
    if (b.flag() && b.flag()) skip_scaling_lists(b);
    b.skip(2);
    if (b.flag()) {
        b.skip(8);
        b.numbers(2);
        b.skip(1);
    }
    PictureSet last;
    const int sets = b.number_up_to(64);
    for (int i = 0; i < sets && !b.bad; ++i) last = read_picture_set(b, i ? &last : nullptr);
    if (b.flag()) {
        const int pictures = b.number_up_to(32);
        for (int i = 0; i < pictures; ++i) b.skip(order_bits + 1);
    }
    b.skip(2);
    if (!b.flag()) return kUnspecified;
    if (b.flag() && b.get(8) == 255) b.skip(32);
    if (b.flag()) b.skip(1);
    if (!b.flag()) return kUnspecified;
    b.skip(4);
    if (!b.flag()) return kUnspecified;
    b.skip(8);
    const int transfer = static_cast<int>(b.get(8));
    return b.bad ? kUnspecified : transfer;
}

bool is_sps(const uint8_t* nal, size_t size) { return size > 2 && ((nal[0] >> 1) & 0x3F) == kSpsType; }

}  // namespace

int hevc_transfer(const uint8_t* data, size_t size) {
    if (!data || size < 4) return kUnspecified;
    if (data[0] == 1) {
        size_t at = 23;
        for (int arrays = size > 22 ? data[22] : 0; arrays > 0 && at + 3 <= size; --arrays) {
            int count = data[at + 1] << 8 | data[at + 2];
            for (at += 3; count > 0 && at + 2 <= size; --count) {
                const size_t length = static_cast<size_t>(data[at] << 8 | data[at + 1]);
                at += 2;
                if (length > size - at) return kUnspecified;
                if (is_sps(data + at, length)) return transfer_of(data + at, length);
                at += length;
            }
        }
        return kUnspecified;
    }
    for (size_t i = 0; i + 3 < size; ++i) {
        if (data[i] || data[i + 1] || data[i + 2] != 1 || !is_sps(data + i + 3, size - i - 3)) continue;
        size_t end = i + 3;
        while (end < size && !(end + 2 < size && !data[end] && !data[end + 1] && data[end + 2] <= 1)) ++end;
        return transfer_of(data + i + 3, end - i - 3);
    }
    return kUnspecified;
}

}  // namespace player
