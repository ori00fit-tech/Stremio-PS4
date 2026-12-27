#include <orbis/libkernel.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>

#include "app/log.h"
#include "app/log_text.h"

#ifndef LOG_NAME
#define LOG_NAME "stremio-ps4-m0.log"
#endif

namespace app {
namespace {
FILE* g_file = nullptr;
std::string* g_path = nullptr;
size_t g_size = 0;
constexpr size_t kMost = 4 * 1024 * 1024;
OrbisPthreadMutex g_mutex;  // musl never locks its files here
}  // namespace

void log_open() {
    scePthreadMutexInit(&g_mutex, nullptr, "log");
    g_path = new std::string("Log: kernel log only (no writable folder)");
    // /data needs the homebrew enabler to lift the sandbox; /download0 may not.
    for (const char* path : {"/data/" LOG_NAME, "/download0/" LOG_NAME}) {
        // Keep the previous run: after a crash it is the one that matters.
        std::rename(path, (std::string(path) + ".old").c_str());
        g_file = std::fopen(path, "w");
        if (g_file) {
            *g_path = std::string("Log: ") + path;
            break;
        }
    }
}

const std::string& log_path() { return *g_path; }

void logf(const char* format, ...) {
    char written[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(written, sizeof written, format, args);
    va_end(args);
    const std::string clean = without_addresses(written);
    const char* line = clean.c_str();
    const unsigned long ms = sceKernelGetProcessTime() / 1000;
    sceKernelDebugOutText(0, "[stremio-ps4] %s\n", line);
    if (g_file) {
        scePthreadMutexLock(&g_mutex);
        // The beginning and the end of a long run matter: the rest is written over.
        if (g_size > kMost) {
            const std::string more = g_path->substr(g_path->find('/')) + ".more";
            std::fclose(g_file);
            g_file = std::fopen(more.c_str(), "w");
            g_size = 0;
        }
        if (g_file) g_size += static_cast<size_t>(std::max(0, std::fprintf(g_file, "%8lu ms  %s\n", ms, line)));
        if (g_file) std::fflush(g_file);  // keep the last lines if the app crashes
        scePthreadMutexUnlock(&g_mutex);
    }
}

void log_hex(const char* label, const void* data, size_t size) {
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t at = 0; at < size; at += 32) {
        char text[3 * 32 + 1] = "";
        for (size_t i = 0; i < 32 && at + i < size; ++i)
            std::snprintf(text + i * 3, 4, "%02x ", bytes[at + i]);
        logf("%s +%03lu: %s", label, static_cast<unsigned long>(at), text);
    }
}

}  // namespace app
