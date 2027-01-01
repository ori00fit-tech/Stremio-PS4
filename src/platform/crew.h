// Work on many rows of pixels, shared between cores: one alone waits for the memory most of
// the time. Only the main thread hands it out.
#pragma once

#include <algorithm>
#include <functional>

#include "platform/threads.h"

namespace platform {

class Crew {
public:
    static constexpr int kHelpers = 2, kParts = 6;

    Crew() : mutex_("crew"), begun_("crew begun"), ended_("crew ended") {
        for (auto& thread : threads_) thread.start("crew", 64 * 1024, [this] { help(); });
    }
    ~Crew() {
        {
            Lock lock(mutex_);
            leave_ = true;
            begun_.wake_all();
        }
        for (auto& thread : threads_) thread.join();
    }

    // Calls `work(from, to)` until all rows are done. Helpers that are busy elsewhere are not
    // waited for: then the caller does their part.
    void share(int rows, const std::function<void(int, int)>& work) {
        Lock lock(mutex_);
        work_ = &work, rows_ = rows, next_ = 0;
        begun_.wake_all();
        take_parts();
        while (running_ > 0) ended_.wait(mutex_);
        work_ = nullptr;
    }

private:
    // With the lock held, which it gives up while it works.
    void take_parts() {
        while (work_ && next_ < kParts) {
            const int part = next_++;
            const auto* const work = work_;
            const int from = rows_ * part / kParts, to = rows_ * (part + 1) / kParts;
            ++running_;
            mutex_.unlock();
            if (from < to) (*work)(from, to);
            mutex_.lock();
            if (--running_ == 0) ended_.wake_one();
        }
    }
    void help() {
#ifdef PS4
        scePthreadSetprio(scePthreadSelf(), 700);  // as the main thread, which waits for it
#endif
        Lock lock(mutex_);
        while (!leave_) {
            take_parts();
            if (!leave_) begun_.wait(mutex_);
        }
    }

    Mutex mutex_;
    Condition begun_, ended_;
    const std::function<void(int, int)>* work_ = nullptr;
    int rows_ = 0, next_ = kParts, running_ = 0;
    bool leave_ = false;
    Thread threads_[kHelpers];
};

// Never ends: it is there as long as the application.
inline void share(int rows, const std::function<void(int, int)>& work) {
    static Crew* const crew = new Crew;
    crew->share(rows, work);
}

}  // namespace platform
