// 1080p double-buffered output through libSceVideoOut.
#pragma once

#include <orbis/libkernel.h>

#include <vector>

#include "ui/canvas.h"

namespace ui {

class Display {
public:
    static constexpr int kWidth = 1920, kHeight = 1080;

    // Returns 0 or the error code; `failed_step()` names the failing call.
    int init();
    const char* failed_step() const { return step_; }

    // Drawing happens in normal cached memory: the scan-out buffers are
    // write-combined and very slow to read back for blending.
    Canvas canvas() { return Canvas(back_.data(), kWidth, kHeight, kWidth); }
    // Copies the canvas to the hidden buffer, which is on screen with the next refresh. Waits
    // only for the one before: the time until the refresh is for the next picture.
    // `shared`: on several cores, for the lists. Films need those for themselves.
    void present(bool shared = false);
    double copy_ms() const { return copy_ms_; }  // of late

private:
    void wait_for_flip();

    std::vector<uint32_t> back_;
    void* buffers_[2] = {};
    int handle_ = -1;
    int index_ = 0;
    int64_t frame_ = 0;
    double copy_ms_ = 0;
    OrbisKernelEqueue queue_ = {};
    const char* step_ = "";
};

}  // namespace ui
