// Judges a source while it plays, by what arrives and not by what it promised.
// Platform independent.
#pragma once

#include <cstdint>
#include <vector>

namespace app {

// Some addresses lead to a notice of a minute instead of the film: "removed", "being
// prepared". Of a series the length of all episodes together is stated at times.
constexpr bool far_too_short(uint64_t length_ms, int stated_minutes, bool episode) {
    return length_ms > 0 && stated_minutes >= 10 && length_ms < (episode ? 3 * 60000 : static_cast<uint64_t>(stated_minutes) * 60000 / 4);
}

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
