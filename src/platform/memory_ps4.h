#pragma once

#include <orbis/libkernel.h>

#include <cstddef>

// The SDK declares the last two as numbers.
extern "C" int32_t available_direct_memory(off_t from, off_t to, size_t align, off_t* place, size_t* size)
    __asm__("sceKernelAvailableDirectMemorySize");

namespace platform {

struct FreeMemory {
    size_t application = 0, video = 0;  // bytes
};
inline FreeMemory free_memory() {
    FreeMemory free;
    off_t place = 0;
    sceKernelAvailableFlexibleMemorySize(&free.application);
    available_direct_memory(0, sceKernelGetDirectMemorySize(), 0, &place, &free.video);
    return free;
}

}  // namespace platform
