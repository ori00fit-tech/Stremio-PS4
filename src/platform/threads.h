// Threads and locks for code that runs on the console and in tests on a computer.
// On the console musl's own are not to be trusted, so these are the system's.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#ifdef PS4
#include <orbis/libkernel.h>
#else
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#endif

namespace platform {

class Mutex {
public:
#ifdef PS4
    explicit Mutex(const char* name) { scePthreadMutexInit(&mutex_, nullptr, name); }
    ~Mutex() { scePthreadMutexDestroy(&mutex_); }
    void lock() { scePthreadMutexLock(&mutex_); }
    void unlock() { scePthreadMutexUnlock(&mutex_); }
#else
    explicit Mutex(const char*) {}
    void lock() { mutex_.lock(); }
    void unlock() { mutex_.unlock(); }
#endif
    Mutex(const Mutex&) = delete;
    Mutex& operator=(const Mutex&) = delete;

private:
    friend class Condition;
#ifdef PS4
    OrbisPthreadMutex mutex_ = {};
#else
    std::mutex mutex_;
#endif
};

class Lock {
public:
    explicit Lock(Mutex& mutex) : mutex_(mutex) { mutex_.lock(); }
    ~Lock() { mutex_.unlock(); }
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;

private:
    Mutex& mutex_;
};

class Condition {
public:
#ifdef PS4
    explicit Condition(const char* name) { scePthreadCondInit(&condition_, nullptr, name); }
    ~Condition() { scePthreadCondDestroy(&condition_); }
    void wait(Mutex& held) { scePthreadCondWait(&condition_, &held.mutex_); }
    // False when the time was up.
    bool wait_for(Mutex& held, uint32_t us) { return scePthreadCondTimedwait(&condition_, &held.mutex_, us) == 0; }
    void wake_one() { scePthreadCondSignal(&condition_); }
    void wake_all() { scePthreadCondBroadcast(&condition_); }
#else
    explicit Condition(const char*) {}
    void wait(Mutex& held) {
        std::unique_lock<std::mutex> lock(held.mutex_, std::adopt_lock);
        condition_.wait(lock);
        lock.release();
    }
    bool wait_for(Mutex& held, uint32_t us) {
        std::unique_lock<std::mutex> lock(held.mutex_, std::adopt_lock);
        const bool woken = condition_.wait_for(lock, std::chrono::microseconds(us)) == std::cv_status::no_timeout;
        lock.release();
        return woken;
    }
    void wake_one() { condition_.notify_one(); }
    void wake_all() { condition_.notify_all(); }
#endif
    Condition(const Condition&) = delete;
    Condition& operator=(const Condition&) = delete;

private:
#ifdef PS4
    OrbisPthreadCond condition_ = {};
#else
    std::condition_variable condition_;
#endif
};

// Runs `work` until it returns; the destructor waits for that.
class Thread {
public:
    Thread() = default;
    ~Thread() { join(); }
    Thread(const Thread&) = delete;
    Thread& operator=(const Thread&) = delete;

    // Background threads give way to the picture: the console never interrupts a
    // thread for another one of the same priority. False: no thread.
    bool start(const char* name, size_t stack, std::function<void()> work) {
        join();
        work_ = std::move(work);
#ifdef PS4
        OrbisPthreadAttr attributes;
        scePthreadAttrInit(&attributes);
        scePthreadAttrSetstacksize(&attributes, stack);
        running_ = scePthreadCreate(&thread_, &attributes, main, this, name) >= 0;
        scePthreadAttrDestroy(&attributes);
#else
        (void)name;
        (void)stack;
        thread_ = std::thread(work_);
        running_ = true;
#endif
        return running_;
    }
    void join() {
        if (!running_) return;
#ifdef PS4
        scePthreadJoin(thread_, nullptr);
#else
        thread_.join();
#endif
        running_ = false;
    }

private:
#ifdef PS4
    static void* main(void* self) {
        constexpr int kBackground = 730;  // the main thread has 700, lower wins
        scePthreadSetprio(scePthreadSelf(), kBackground);
        static_cast<Thread*>(self)->work_();
        return nullptr;
    }
    OrbisPthread thread_ = {};
#else
    std::thread thread_;
#endif
    std::function<void()> work_;
    bool running_ = false;
};

inline uint64_t now_us() {
#ifdef PS4
    return sceKernelGetProcessTime();
#else
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
#endif
}

inline void sleep_us(uint32_t us) {
#ifdef PS4
    sceKernelUsleep(us);
#else
    std::this_thread::sleep_for(std::chrono::microseconds(us));
#endif
}

}  // namespace platform
