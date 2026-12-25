// Whether Rust code works on the console at all is open. Every step is in the log
// before it runs; a notification shows the result.
#include <orbis/SystemService.h>
#include <orbis/libkernel.h>
#include <sys/types.h>

#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "app/log.h"
#include "stremio/stremio_core.h"

// Rust's library takes the addresses of these, which the console would have to know
// before main(). A jump makes each an ordinary call, bound when it is first used.
#define JUMP(name) __asm__(".text\n.globl __wrap_" #name "\n__wrap_" #name ": jmp __real_" #name "@PLT\n")
JUMP(read);
JUMP(write);
JUMP(writev);
JUMP(lseek);
JUMP(close);
JUMP(stat);
JUMP(mmap);
JUMP(munmap);
JUMP(pthread_key_create);
JUMP(pthread_key_delete);
JUMP(pthread_setspecific);

// musl's strerror_r() reads the language from per-thread data the console's threads
// do not have.
extern "C" int __xpg_strerror_r(int code, char* out, size_t size) {
    std::snprintf(out, size, "system error %d", code);
    return 0;
}

// Linux calls. FreeBSD's urandom never waits once the system has started.
extern "C" ssize_t getrandom(void* out, size_t size, unsigned) {
    const int file = sceKernelOpen("/dev/urandom", 0 /* read only */, 0);
    if (file < 0) return -1;
    const auto n = static_cast<ssize_t>(sceKernelRead(file, out, size));
    sceKernelClose(file);
    return n > 0 ? n : -1;
}
extern "C" pid_t gettid() { return scePthreadGetthreadid(); }

namespace {
struct Work {
    std::vector<uint8_t> manifest;
    std::string wrong;
};

void* steps(void* argument) {
    Work& work = *static_cast<Work*>(argument);
    const auto expect = [&](const char* step, int64_t want, int64_t got) {
        app::logf("%s: %" PRId64 ", expected %" PRId64, step, got, want);
        if (got != want && work.wrong.empty()) work.wrong = step;
    };
    app::logf("step: thread-local data");
    const uint32_t first = core_thread_calls();
    expect("thread-local data, first", 1, first);
    expect("thread-local data, second", 2, core_thread_calls());
    app::logf("step: hash map");
    expect("hash map", 499500, core_hash_map());
    app::logf("step: manifest");
    expect("catalogs", 1, core_manifest_catalogs(work.manifest.data(), work.manifest.size()));
    expect("streams", 1, core_manifest_has_streams(work.manifest.data(), work.manifest.size()));
    expect("broken manifest", -1, core_manifest_catalogs(work.manifest.data(), 20));
    return nullptr;
}

void run(Work& work) {
    std::FILE* file = std::fopen("/app0/assets/m0/manifest.json", "rb");
    if (!file) {
        work.wrong = "cannot read the manifest";
        return;
    }
    work.manifest.resize(4096);
    work.manifest.resize(std::fread(work.manifest.data(), 1, work.manifest.size(), file));
    std::fclose(file);

    steps(&work);
    if (!work.wrong.empty()) return;
    app::logf("the same on a second thread");
    OrbisPthreadAttr attributes;
    scePthreadAttrInit(&attributes);
    scePthreadAttrSetstacksize(&attributes, 1024 * 1024);
    OrbisPthread thread = {};
    const int rc = scePthreadCreate(&thread, &attributes, steps, &work, "core");
    scePthreadAttrDestroy(&attributes);
    if (rc < 0) work.wrong = "creating a thread";
    else scePthreadJoin(thread, nullptr);
}

void notify(const std::string& text) {
    OrbisNotificationRequest request = {};
    request.type = NotificationRequest;
    request.targetId = -1;
    std::snprintf(request.message, sizeof request.message, "%s", text.c_str());
    const int rc = sceKernelSendNotificationRequest(0, &request, sizeof request, 0);
    app::logf("notification: 0x%08X", static_cast<unsigned>(rc));
}
}  // namespace

int main() {
    app::log_open();
    app::logf("Stremio core test " APP_VERSION);
    sceSystemServiceHideSplashScreen();
    Work work;
    run(work);
    const std::string result = work.wrong.empty() ? "PASS: Rust and stremio-core work" : "FAIL: " + work.wrong;
    app::logf("%s", result.c_str());
    notify("Stremio core test\n" + result);
    sceKernelUsleep(5000000);
    app::logf("exit");
    sceSystemServiceLoadExec("exit", nullptr);
    for (;;) sceKernelUsleep(1000000);
}
