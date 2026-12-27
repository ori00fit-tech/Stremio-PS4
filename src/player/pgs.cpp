#include "player/pgs.h"

#include <algorithm>

namespace player {
namespace {

constexpr int kPalette = 0x14, kObject = 0x15, kComposition = 0x16, kEnd = 0x80;
constexpr int kLargest = 4096;
constexpr size_t kMaxObjects = 64, kMaxPacked = 4 << 20;

int two(const uint8_t* p) { return p[0] << 8 | p[1]; }

uint32_t to_color(const std::array<uint8_t, 4>& c, bool hd) {
    const double y = 1.164384 * (c[0] - 16), cr = c[1] - 128, cb = c[2] - 128;
    const auto level = [](double v) { return static_cast<uint32_t>(std::clamp(v + 0.5, 0.0, 255.0)); };
    const uint32_t r = level(y + (hd ? 1.792741 : 1.596027) * cr);
    const uint32_t g = level(y - (hd ? 0.213249 : 0.391762) * cb - (hd ? 0.532909 : 0.812968) * cr);
    const uint32_t b = level(y + (hd ? 2.112402 : 2.017232) * cb);
    return static_cast<uint32_t>(c[3]) << 24 | r << 16 | g << 8 | b;
}

// Runs of one colour, line by line. What is missing stays 0.
std::vector<uint8_t> unpack(const std::vector<uint8_t>& in, int w, int h) {
    std::vector<uint8_t> out(static_cast<size_t>(w) * static_cast<size_t>(h));
    int x = 0, y = 0;
    for (size_t at = 0; at < in.size() && y < h;) {
        int color = in[at++], run = 1;
        if (color == 0) {
            if (at >= in.size()) break;
            const int flags = in[at++];
            if (flags == 0) {
                x = 0;
                ++y;
                continue;
            }
            run = flags & 0x3F;
            if (flags & 0x40) run = run << 8 | (at < in.size() ? in[at++] : 0);
            if (flags & 0x80) color = at < in.size() ? in[at++] : 0;
        }
        run = std::min(run, w - x);
        std::fill_n(out.begin() + static_cast<std::ptrdiff_t>(y) * w + x, run, static_cast<uint8_t>(color));
        x += run;
    }
    return out;
}

}  // namespace

size_t SubtitlePicture::bytes() const {
    size_t sum = sizeof *this;
    for (const Part& p : parts) sum += p.pixels.size();
    return sum;
}

bool PgsDecoder::decode(const uint8_t* data, size_t size, std::shared_ptr<const SubtitlePicture>& picture) {
    bool changed = false;
    while (size >= 3) {
        const int type = data[0];
        const auto length = static_cast<size_t>(two(data + 1));
        data += 3, size -= 3;
        if (length > size) break;
        if (type == kEnd) {
            if (composed_) {
                picture = compose();
                changed = true;
            }
            composed_ = false;
        } else {
            segment(type, data, length);
        }
        data += length, size -= length;
    }
    return changed;
}

void PgsDecoder::segment(int type, const uint8_t* p, size_t size) {
    if (type == kComposition && size >= 11) {
        width_ = two(p), height_ = two(p + 2);
        if (p[7] != 0) {  // stands on its own: nothing from before is used
            objects_.clear();
            palettes_.clear();
        }
        palette_ = p[9];
        places_.clear();
        const uint8_t* at = p + 11;
        for (int left = p[10]; left > 0 && at + 8 <= p + size; --left) {
            Place place{two(at), two(at + 4), two(at + 6), (at[3] & 0x80) != 0};
            at += 8;
            if (place.cropped) {
                if (at + 8 > p + size) break;
                place.cut_x = two(at), place.cut_y = two(at + 2), place.cut_w = two(at + 4), place.cut_h = two(at + 6);
                at += 8;
            }
            places_.push_back(place);
        }
        composed_ = true;
    } else if (type == kPalette && size >= 2) {
        Palette& palette = palettes_[p[0]];
        for (size_t i = 2; i + 5 <= size; i += 5) palette[p[i]] = {p[i + 1], p[i + 2], p[i + 3], p[i + 4]};
    } else if (type == kObject && size >= 4) {
        const int id = two(p);
        const bool first = p[3] & 0x80;
        if (first ? size < 11 || (objects_.size() >= kMaxObjects && !objects_.count(id)) : !objects_.count(id)) return;
        Object& object = objects_[id];
        if (first) object = {two(p + 7), two(p + 9), {}};
        const size_t skip = first ? 11 : 4;
        if (object.packed.size() + size > kMaxPacked) return;
        object.packed.insert(object.packed.end(), p + skip, p + size);
    }
}

std::shared_ptr<const SubtitlePicture> PgsDecoder::compose() const {
    const auto palette = palettes_.find(palette_);
    if (palette == palettes_.end() || width_ <= 0 || height_ <= 0 || width_ > kLargest || height_ > kLargest) return nullptr;
    auto picture = std::make_shared<SubtitlePicture>();
    picture->width = width_, picture->height = height_;
    for (size_t i = 0; i < 256; ++i) picture->colors[i] = to_color(palette->second[i], height_ > 576);
    for (const Place& place : places_) {
        const auto found = objects_.find(place.object);
        if (found == objects_.end() || picture->parts.size() >= 2) continue;  // a disc has two at most
        const Object& o = found->second;
        if (o.w <= 0 || o.h <= 0 || o.w > width_ || o.h > height_) continue;
        SubtitlePicture::Part part{place.x, place.y, o.w, o.h, unpack(o.packed, o.w, o.h)};
        if (place.cropped) {
            const int x = std::min(place.cut_x, o.w), y = std::min(place.cut_y, o.h);
            const int w = std::min(place.cut_w, o.w - x), h = std::min(place.cut_h, o.h - y);
            if (w <= 0 || h <= 0) continue;
            for (int row = 0; row < h; ++row)
                std::copy_n(part.pixels.begin() + static_cast<std::ptrdiff_t>(y + row) * o.w + x, w,
                            part.pixels.begin() + static_cast<std::ptrdiff_t>(row) * w);
            part.pixels.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
            part.w = w, part.h = h;
        }
        picture->parts.push_back(std::move(part));
    }
    return picture->parts.empty() ? nullptr : picture;
}

}  // namespace player
