#include "ui/display_ps4.h"

#include <orbis/VideoOut.h>

#include <emmintrin.h>

#include <cstring>

#include "platform/crew.h"

namespace ui {
namespace {
constexpr size_t kAlign = 2 * 1024 * 1024;
constexpr size_t kFrameBytes = size_t{Display::kWidth} * Display::kHeight * 4;
constexpr size_t kBufferBytes = (kFrameBytes + kAlign - 1) / kAlign * kAlign;
constexpr int kWriteCombinedGarlic = 3;
constexpr int kProtCpuGpuReadWrite = 0x33;
constexpr uint32_t kFormatA8R8G8B8Srgb = 0x80000000;
}  // namespace

int Display::init() {
    back_.assign(size_t{kWidth} * kHeight, 0xFF000000u);

    step_ = "sceVideoOutOpen";
    handle_ = sceVideoOutOpen(ORBIS_VIDEO_USER_MAIN, ORBIS_VIDEO_OUT_BUS_MAIN, 0, nullptr);
    if (handle_ < 0) return handle_;

    step_ = "sceKernelCreateEqueue";
    int rc = sceKernelCreateEqueue(&queue_, "flip");
    if (rc < 0) return rc;
    step_ = "sceVideoOutAddFlipEvent";
    rc = sceVideoOutAddFlipEvent(queue_, handle_, nullptr);
    if (rc < 0) return rc;

    step_ = "sceKernelAllocateDirectMemory";
    off_t physical = 0;
    rc = sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), 2 * kBufferBytes, kAlign,
                                       kWriteCombinedGarlic, &physical);
    if (rc < 0) return rc;
    step_ = "sceKernelMapDirectMemory";
    void* memory = nullptr;
    rc = sceKernelMapDirectMemory(&memory, 2 * kBufferBytes, kProtCpuGpuReadWrite, 0, physical,
                                  kAlign);
    if (rc < 0) return rc;
    std::memset(memory, 0, 2 * kBufferBytes);
    buffers_[0] = memory;
    buffers_[1] = static_cast<uint8_t*>(memory) + kBufferBytes;

    step_ = "sceVideoOutRegisterBuffers";
    OrbisVideoOutBufferAttribute attribute = {};
    sceVideoOutSetBufferAttribute(&attribute, kFormatA8R8G8B8Srgb,
                                  ORBIS_VIDEO_OUT_TILING_MODE_LINEAR,
                                  ORBIS_VIDEO_OUT_ASPECT_RATIO_16_9, kWidth, kHeight, kWidth);
    rc = sceVideoOutRegisterBuffers(handle_, 0, buffers_, 2, &attribute);
    if (rc < 0) return rc;
    sceVideoOutSetFlipRate(handle_, ORBIS_VIDEO_OUT_FLIP_60HZ);
    step_ = "";
    return 0;
}

void Display::present(bool shared) {
    wait_for_flip();
    const uint64_t from = sceKernelGetProcessTime();
    const auto copy = [&](int top, int end) {
        const size_t at = size_t{kWidth} * static_cast<size_t>(top);
        std::memcpy(static_cast<uint32_t*>(buffers_[index_]) + at, back_.data() + at, size_t{kWidth} * 4 * static_cast<size_t>(end - top));
        _mm_sfence();  // what this core still holds back
    };
    if (shared) platform::share(kHeight, copy);
    else copy(0, kHeight);
    const double ms = static_cast<double>(sceKernelGetProcessTime() - from) / 1000;
    copy_ms_ += (ms - copy_ms_) * (copy_ms_ > 0 ? 0.05 : 1);
    if (sceVideoOutSubmitFlip(handle_, index_, ORBIS_VIDEO_OUT_FLIP_VSYNC, frame_ + 1) < 0) return;
    ++frame_;
    index_ ^= 1;
}

// Until then the hidden buffer is still the one on screen.
void Display::wait_for_flip() {
    while (frame_ > 0) {
        OrbisVideoOutFlipStatus status = {};
        if (sceVideoOutGetFlipStatus(handle_, &status) < 0 || status.flipArg >= frame_) return;
        OrbisKernelEvent event;
        int count = 0;
        OrbisKernelUseconds timeout = 100000;
        if (sceKernelWaitEqueue(queue_, &event, 1, &count, &timeout) != 0) return;
    }
}

}  // namespace ui
