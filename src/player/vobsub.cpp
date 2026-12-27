#include "player/vobsub.h"

#include <algorithm>
#include <cstdlib>

namespace player {
namespace {

constexpr int kLargest = 4096;

size_t two(const uint8_t* p) { return size_t{p[0]} << 8 | p[1]; }

// Runs of two-bit colours. The even lines and the odd ones are kept apart.
void unpack(const uint8_t* data, size_t size, size_t at, int first_line, SubtitlePicture::Part& part) {
    size_t nibble = at * 2;
    const auto next = [&]() -> unsigned {
        const unsigned value = nibble / 2 < size ? data[nibble / 2] >> (nibble % 2 ? 0 : 4) & 15u : 0;
        ++nibble;
        return value;
    };
    for (int y = first_line; y < part.h && nibble / 2 < size; y += 2) {
        uint8_t* line = part.pixels.data() + static_cast<size_t>(y) * static_cast<size_t>(part.w);
        for (int x = 0; x < part.w;) {
            unsigned code = next();
            for (unsigned limit = 4; code < limit && limit <= 0x40; limit *= 4) code = code << 4 | next();
            int run = static_cast<int>(code >> 2);
            if (run == 0) run = part.w;  // to the end of the line
            run = std::min(run, part.w - x);
            std::fill_n(line + x, run, static_cast<uint8_t>(code & 3));
            x += run;
        }
        nibble += nibble % 2;
    }
}

}  // namespace

void VobsubDecoder::open(const std::string& header, int width, int height, bool wide) {
    *this = {};
    wide_ = wide;
    if (width > 0 && height > 0) width_ = width, height_ = height;
    for (size_t at = 0; at < header.size();) {
        const size_t end = std::min(header.find('\n', at), header.size());
        const std::string line = header.substr(at, end - at);
        at = end + 1;
        if (line.compare(0, 5, "size:") == 0) {
            char* rest = nullptr;
            const long w = std::strtol(line.c_str() + 5, &rest, 10), h = *rest == 'x' ? std::strtol(rest + 1, nullptr, 10) : 0;
            if (w > 0 && h > 0 && w <= kLargest && h <= kLargest) width_ = static_cast<int>(w), height_ = static_cast<int>(h);
        } else if (line.compare(0, 8, "palette:") == 0) {
            const char* from = line.c_str() + 8;
            for (uint32_t& color : colors_) {
                char* rest = nullptr;
                color = static_cast<uint32_t>(std::strtoul(from, &rest, 16)) & 0xFFFFFF;
                if (rest == from) break;
                has_colors_ = true;
                for (from = rest; *from == ',' || *from == ' ';) ++from;
            }
        }
    }
}

bool VobsubDecoder::decode(const uint8_t* data, size_t size, std::shared_ptr<const SubtitlePicture>& picture, int64_t& start_us,
                           int64_t& end_us) const {
    if (size < 4) return false;
    size = std::min(size, two(data));
    size_t at = size < 4 ? size : two(data + 2);
    const size_t commands = at;
    std::array<uint8_t, 4> color{}, alpha{};
    size_t lines[2] = {0, 0};
    int x1 = 0, y1 = 0, x2 = -1, y2 = -1;
    start_us = end_us = -1;
    // What is to be done, and when. A later part may only change the colours, to fade.
    for (;;) {
        if (at + 4 > size) break;
        const int64_t time_us = static_cast<int64_t>(two(data + at)) * 1024 * 100 / 9;
        const size_t following = two(data + at + 2);
        for (size_t p = at + 4, need = 0; p < size; p += need) {
            const uint8_t command = data[p++];
            need = command == 3 || command == 4 ? 2 : command == 5 ? 6 : command == 6 ? 4 : command == 7 && p + 2 <= size ? std::max<size_t>(2, two(data + p)) : 0;
            if (command > 7 || p + need > size) break;
            const uint8_t* d = data + p;
            if (command <= 1 && start_us < 0) start_us = time_us;
            if (command == 2) end_us = time_us;
            if (command == 3) color = {static_cast<uint8_t>(d[1] & 15), static_cast<uint8_t>(d[1] >> 4), static_cast<uint8_t>(d[0] & 15), static_cast<uint8_t>(d[0] >> 4)};
            if (command == 4) {
                const std::array<uint8_t, 4> fresh{static_cast<uint8_t>(d[1] & 15), static_cast<uint8_t>(d[1] >> 4), static_cast<uint8_t>(d[0] & 15), static_cast<uint8_t>(d[0] >> 4)};
                for (size_t i = 0; i < 4; ++i) alpha[i] = std::max(alpha[i], fresh[i]);
            }
            if (command == 5) {
                x1 = d[0] << 4 | d[1] >> 4, x2 = (d[1] & 15) << 8 | d[2];
                y1 = d[3] << 4 | d[4] >> 4, y2 = (d[4] & 15) << 8 | d[5];
            }
            if (command == 6) lines[0] = two(d), lines[1] = two(d + 2);
        }
        if (following <= at) break;  // the last one leads to itself
        at = following;
    }
    if (start_us < 0 || x2 < x1 || y2 < y1 || lines[0] < 4 || lines[1] < 4) return false;
    if (end_us <= start_us) end_us = -1;

    const auto made = std::make_shared<SubtitlePicture>();
    made->width = std::max(width_, x2 + 1), made->height = std::max(height_, y2 + 1);
    // The pixels of a DVD are not square.
    if (width_ <= 720 && (height_ == 480 || height_ == 576)) made->shape_w = wide_ ? 16 : 4, made->shape_h = wide_ ? 9 : 3;
    SubtitlePicture::Part part{x1, y1, x2 - x1 + 1, y2 - y1 + 1, {}};
    part.pixels.resize(static_cast<size_t>(part.w) * static_cast<size_t>(part.h));
    for (int field = 0; field < 2; ++field) unpack(data, std::min(size, std::max<size_t>(commands, 4)), lines[field], field, part);
    // Without the colours: white letters with a black edge, as most are.
    constexpr uint32_t kGuess[4] = {0x000000, 0xFFFFFF, 0x000000, 0x808080};
    for (size_t i = 0; i < 4; ++i) made->colors[i] = uint32_t{alpha[i]} * 17 << 24 | (has_colors_ ? colors_[color[i]] : kGuess[i]);
    made->parts.push_back(std::move(part));
    picture = made;
    return true;
}

}  // namespace player
