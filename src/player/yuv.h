// NV12 (limited range) to XRGB conversion for CPU presentation.
#pragma once

#include <cstdint>

namespace player {

// Shows HDR pictures (BT.2020, up to 1000 nits) on an ordinary screen.
struct HdrTables {
    explicit HdrTables(bool hlg);  // otherwise PQ
    int16_t light[2048];     // of a colour signal of 0..2040: tone mapped, 16383 is white
    uint8_t signal[16384];   // of that light, for the screen
};

struct Nv12Image {
    const uint8_t* y;
    const uint8_t* uv;  // interleaved Cb, Cr
    int pitch;          // bytes per row, same for both planes
    int width, height;  // visible size
    bool deep = false;  // 10 bits: samples are 16-bit numbers from 0 to 1023
    const HdrTables* hdr = nullptr;  // only for 10 bits
};

struct Rect {
    int x, y, w, h;
};

// Largest centred rectangle with the source's aspect ratio (square pixels).
Rect fit(int src_w, int src_h, int dst_w, int dst_h);

// Converts one row of `width` pixels. BT.709 when `hd`, otherwise BT.601.
void nv12_row(const uint8_t* y, const uint8_t* uv, uint32_t* out, int width, bool hd);
void nv12_row_scalar(const uint8_t* y, const uint8_t* uv, uint32_t* out, int width, bool hd);
// The same for 10-bit samples.
void nv12_row(const uint16_t* y, const uint16_t* uv, uint32_t* out, int width, bool hd);
void nv12_row_scalar(const uint16_t* y, const uint16_t* uv, uint32_t* out, int width, bool hd);

void hdr_row(const uint16_t* y, const uint16_t* uv, uint32_t* out, int width, const HdrTables& tables);

// Draws `image` into `rect` of the destination (nearest-neighbour scaling).
// `rect` must lie inside the destination.
void draw_nv12(const Nv12Image& image, uint32_t* dst, int dst_stride, Rect rect);
// Only the rows [from, to) of `rect`, so that several threads can share the work.
void draw_nv12(const Nv12Image& image, uint32_t* dst, int dst_stride, Rect rect, int from, int to);

}  // namespace player
