#include "app/crash_ps4.h"

#include <orbis/libkernel.h>
#include <signal.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>

#include "app/log.h"

// From the linker script. The code starts at address 0 of the ELF file.
extern "C" const char __text_start[], __eh_frame_start[];

namespace app {
namespace {

constexpr char kPath[] = "/data/stremio-ps4-crash.log", kOldPath[] = "/data/stremio-ps4-crash.log.old";
// The kernel's numbers; musl's header has Linux's.
constexpr int kWatched[] = {4 /* ill */, 6 /* abort */, 8 /* fpe */, 10 /* bus */, 11 /* segv */, 12 /* sys */};
constexpr int kSaSiginfo = 0x40;
constexpr int kWriteCreateTruncate = 0x0001 | 0x0200 | 0x0400;
// Where the kernel puts the registers (measured by ps4-kit,
// https://github.com/iHaiDeeZ/ps4-kit).
constexpr size_t kRegisters = 0x40, kFaultAddress = 24;
constexpr int kRip = 20, kRsp = 23;
constexpr const char* kNames[] = {"onstack", "rdi", "rsi", "rdx", "rcx", "r8",  "r9",  "rax",
                                  "rbx",     "rbp", "r10", "r11", "r12", "r13", "r14", "r15"};
constexpr size_t kPage = 0x4000;

// The handler must not allocate or take locks: the crashed thread may hold them.
void print(int file, const char* format, ...) {
    char line[256];
    va_list args;
    va_start(args, format);
    const int n = std::vsnprintf(line, sizeof line, format, args);
    va_end(args);
    if (n > 0) sceKernelWrite(file, line, std::min<size_t>(static_cast<size_t>(n), sizeof line - 1));
}

bool in_code(uint64_t address) {
    return address >= reinterpret_cast<uint64_t>(__text_start) &&
           address < reinterpret_cast<uint64_t>(__eh_frame_start);
}
unsigned long offset(uint64_t address) { return address - reinterpret_cast<uint64_t>(__text_start); }

void on_signal(int number, siginfo_t* info, void* context) {
    // Only the first crash counts. Returning runs the faulty instruction again, now
    // with the system's own handling.
    const struct sigaction system_default = {};
    for (const int s : kWatched) sigaction(s, &system_default, nullptr);
    static std::atomic<bool> reported{false};
    if (reported.exchange(true)) return;

    uint64_t registers[24], fault;
    std::memcpy(registers, static_cast<const char*>(context) + kRegisters, sizeof registers);
    std::memcpy(&fault, reinterpret_cast<const char*>(info) + kFaultAddress, sizeof fault);
    const uint64_t rip = registers[kRip], rsp = registers[kRsp];
    const int file = sceKernelOpen(kPath, kWriteCreateTruncate, 0666);
    if (file < 0) return;
    print(file, "Signal %d at %s0x%lx, address 0x%lx, after %lu ms, version %s\n", number, in_code(rip) ? "code " : "",
          in_code(rip) ? offset(rip) : rip, fault, sceKernelGetProcessTime() / 1000, APP_VERSION);
    for (int i = 1; i < 16; ++i) print(file, "%s 0x%lx%s", kNames[i], registers[i], i % 5 ? "  " : "\n");
    print(file, "rsp 0x%lx\nCode addresses on the stack:\n", rsp);
    // To the end of the page only: what is above it may not be mapped.
    const uint64_t end = (rsp / kPage + 1) * kPage;
    int found = 0;
    for (uint64_t at = (rsp + 7) & ~7ul; at < end && found < 60; at += 8) {
        const uint64_t value = *reinterpret_cast<const uint64_t*>(at);
        if (in_code(value)) print(file, "0x%lx%s", offset(value), ++found % 8 ? " " : "\n");
    }
    print(file, "\n");
    sceKernelClose(file);
}

}  // namespace

std::string crash_watch() {
    std::string report;
    if (FILE* f = std::fopen(kPath, "r")) {
        char text[4096];
        const size_t n = std::fread(text, 1, sizeof text, f);
        std::fclose(f);
        report.assign(text, n);
        std::rename(kPath, kOldPath);
    }
    for (const int s : kWatched) {
        struct sigaction action = {};
        action.__sa_handler.__sa_sigaction = on_signal;
        action.sa_flags = kSaSiginfo;
        if (sigaction(s, &action, nullptr) != 0) logf("crash: signal %d cannot be watched", s);
    }
    return report;
}

}  // namespace app
