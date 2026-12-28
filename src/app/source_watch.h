// Judges a source while it plays, by what arrives and not by what it promised.
// Platform independent.
#pragma once

#include <cstdint>
#include <vector>

namespace app {

class SourceWatch {
public:
    enum class Verdict {
        Fine,
        Weak,  // it will probably stop soon: offer another one
        Bad,   // it does not carry the film
    };
    struct Moment {
        uint64_t now_us = 0;  // since any time, but always the same
        bool started = false, paused = false;
        bool waiting = false;     // no new picture though there should be one
        uint64_t ahead_ms = 0;    // of the film, read already
        double speed = -1;        // bytes a second, below 0: not measured
        double needed = 0;        // the same for the film, 0: not known
    };

    // Call several times a second. Opening begins with the first call.
    Verdict at(const Moment& m);
    // The user went somewhere else in the film: waiting is no surprise then.
    void jumped(uint64_t now_us);

private:
    static constexpr uint64_t kNever = ~uint64_t{0};
    uint64_t began_ = kNever, waiting_since_ = kNever, short_since_ = kNever, patient_until_ = 0;
    bool counted_ = false;  // this wait
    std::vector<uint64_t> waits_;  // when those of the last minutes began
};

}  // namespace app
