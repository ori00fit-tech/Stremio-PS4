// What Rust's standard library expects from Linux and the console does differently.
#include "platform/rust_ps4.h"

#include <errno.h>
#include <orbis/libkernel.h>
#include <sys/types.h>
#include <time.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>

#include "platform/threads.h"

// Rust's library takes the addresses of these, which the console would have to know
// before main(). A jump makes each an ordinary call, bound when it is first used. The
// linker leads all calls here, see packaging/package.cmake.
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
JUMP(sched_yield);

namespace {

constexpr int kMonotonic = 4;  // FreeBSD's CLOCK_MONOTONIC; its 1 is something else

// Threads waiting for a number in memory to change, sorted by its address.
struct Waiter {
    const uint32_t* address;
    bool woken;
    Waiter* next;
};
struct Bucket {
    platform::Mutex mutex{"futex"};
    platform::Condition changed{"futex"};
    Waiter* waiters = nullptr;
};
constexpr size_t kBuckets = 64;
Bucket* g_buckets = nullptr;

Bucket& bucket_of(const uint32_t* address) {
    return g_buckets[(reinterpret_cast<uintptr_t>(address) >> 2) * 0x9E3779B1u >> 7 & (kBuckets - 1)];
}

// `until`: on the monotonic clock, null for ever.
long futex_wait(const uint32_t* address, uint32_t expected, const timespec* until) {
    Bucket& b = bucket_of(address);
    const platform::Lock lock(b.mutex);
    if (__atomic_load_n(address, __ATOMIC_SEQ_CST) != expected) {
        errno = EAGAIN;
        return -1;
    }
    Waiter self{address, false, b.waiters};
    b.waiters = &self;
    bool in_time = true;
    while (!self.woken && in_time) {
        if (!until) {
            b.changed.wait(b.mutex);
            continue;
        }
        timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        const int64_t left = (until->tv_sec - now.tv_sec) * 1000000 + (until->tv_nsec - now.tv_nsec) / 1000;
        in_time = left > 0;
        // At most a minute, the console counts in 32 bits.
        if (in_time) b.changed.wait_for(b.mutex, static_cast<uint32_t>(left < 60000000 ? left : 60000000));
    }
    if (self.woken) return 0;
    for (Waiter** at = &b.waiters; *at; at = &(*at)->next)
        if (*at == &self) {
            *at = self.next;
            break;
        }
    errno = ETIMEDOUT;
    return -1;
}

long futex_wake(const uint32_t* address, uint32_t most) {
    Bucket& b = bucket_of(address);
    const platform::Lock lock(b.mutex);
    long woken = 0;
    for (Waiter** at = &b.waiters; *at && static_cast<uint32_t>(woken) < most;) {
        Waiter* w = *at;
        if (w->address != address) {
            at = &w->next;
            continue;
        }
        *at = w->next;  // it may be gone as soon as the lock is
        w->woken = true;
        ++woken;
    }
    if (woken > 0) b.changed.wake_all();
    return woken;
}

}  // namespace

namespace platform {
void prepare_rust() { g_buckets = new Bucket[kBuckets]; }
}  // namespace platform

// Rust's locks are built on this one call. musl's own always fails here, so that a
// waiting thread would spin and never let the others run.
extern "C" ssize_t getrandom(void* out, size_t size, unsigned flags);
extern "C" long syscall(long number, ...) {
    constexpr long kFutex = 202, kGetRandom = 318;
    va_list args;
    va_start(args, number);
    long result = -1;
    if (number == kFutex) {
        const auto* address = va_arg(args, const uint32_t*);
        const int operation = va_arg(args, int) & 0x7F;  // without FUTEX_PRIVATE_FLAG
        const uint32_t value = va_arg(args, uint32_t);
        const auto* time = va_arg(args, const timespec*);
        if (operation == 9) result = futex_wait(address, value, time);  // FUTEX_WAIT_BITSET
        else if (operation == 1) result = futex_wake(address, value);   // FUTEX_WAKE
        else errno = ENOSYS;
    } else if (number == kGetRandom) {
        void* out = va_arg(args, void*);
        const size_t size = va_arg(args, size_t);
        result = getrandom(out, size, 0);
    } else {
        errno = ENOSYS;
    }
    va_end(args);
    return result;
}

extern "C" int __real_clock_gettime(clockid_t clock, timespec* out);
extern "C" int __wrap_clock_gettime(clockid_t clock, timespec* out) {
    return __real_clock_gettime(clock == CLOCK_MONOTONIC ? kMonotonic : clock, out);
}

// Asked to clean up thread-local data when a thread ends. The console's system has no
// such function. Threads that run Rust code live as long as the application.
extern "C" int __cxa_thread_atexit_impl(void (*)(void*), void*, void*) { return 0; }

// musl's strerror_r() reads the language from per-thread data the console's threads
// do not have.
extern "C" int __xpg_strerror_r(int code, char* out, size_t size) {
    std::snprintf(out, size, "system error %d", code);
    return 0;
}

// FreeBSD's urandom never waits once the system has started.
extern "C" ssize_t getrandom(void* out, size_t size, unsigned) {
    const int file = sceKernelOpen("/dev/urandom", 0 /* read only */, 0);
    if (file < 0) return -1;
    const auto n = static_cast<ssize_t>(static_cast<int32_t>(sceKernelRead(file, out, size)));
    sceKernelClose(file);
    return n > 0 ? n : -1;
}
extern "C" pid_t gettid() { return scePthreadGetthreadid(); }
