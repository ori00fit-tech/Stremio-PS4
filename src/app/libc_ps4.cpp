// Replacements for functions of the statically linked musl that do not suit the
// console's threads.
#include <orbis/libkernel.h>

#include <sys/types.h>

#include <cstdio>
#include <ctime>

// musl's malloc calls this while another thread holds its lock. OpenOrbis leaves it
// empty, so the caller spins; the console gives threads of one priority no time
// slices, so a spinning thread can keep the lock's owner from ever running.
// (Found through https://github.com/iHaiDeeZ/ps4-kit, "Platform notes".)
extern "C" void __wait(volatile int*, volatile int*, int, int) { sceKernelUsleep(10); }

// musl's strftime() reads the locale from per-thread data that the console's
// threads do not have. scripts/build-ffmpeg.sh makes FFmpeg call this instead. The
// only use left is the creation date of a file, always in this form.
extern "C" size_t safe_strftime(char* out, size_t size, const char*, const std::tm* t) {
    const int n = std::snprintf(out, size, "%04d-%02d-%02dT%02d:%02d:%02d", t->tm_year + 1900, t->tm_mon + 1,
                                t->tm_mday, t->tm_hour, t->tm_min, t->tm_sec);
    return n > 0 && static_cast<size_t>(n) < size ? static_cast<size_t>(n) : 0;
}

// Rust's library asks for the text of system errors; musl's looks the language up in
// that same per-thread data.
extern "C" int __xpg_strerror_r(int code, char* out, size_t size) {
    std::snprintf(out, size, "system error %d", code);
    return 0;
}

// A Linux call that Rust's hash maps and crypto prefer. FreeBSD's urandom never waits
// once the system has started.
extern "C" ssize_t getrandom(void* out, size_t size, unsigned) {
    const int file = sceKernelOpen("/dev/urandom", 0 /* read only */, 0);
    if (file < 0) return -1;
    const auto n = static_cast<ssize_t>(sceKernelRead(file, out, size));
    sceKernelClose(file);
    return n > 0 ? n : -1;
}

// Only for messages of Rust's library.
extern "C" pid_t gettid() { return scePthreadGetthreadid(); }
