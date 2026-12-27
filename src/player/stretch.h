// Plays sound faster or slower without changing its pitch: pieces of it are left out or
// repeated, joined where the waves fit (WSOLA). At 100 % what comes out is exactly what
// went in. No allocations. Platform independent.
#pragma once

#include <cstddef>
#include <cstdint>

namespace player {

constexpr int kSlowest = 50, kNormalSpeed = 100, kFastest = 200;  // percent
// The next one in the list that people choose from, `now` at its ends.
int next_speed(int now, int step);

class Stretch {
public:
    static constexpr int kStep = 1024;  // samples that come out at once

    void reset();
    // Samples to add() before step() may be called.
    size_t missing(int percent) const;
    // Stereo. Null: silence. `count`: no more than missing().
    void add(const int16_t* samples, size_t count);
    // Where in the sound the next step() begins: samples before the end of what was added.
    double behind() const { return static_cast<double>(size_) - at_; }
    // Writes kStep stereo samples.
    void step(int percent, int16_t* out);

private:
    static constexpr int kJoin = 384;     // samples that are faded from one piece to the next
    static constexpr int kSearch = 720;   // how far away a piece may be from where it should be
    static constexpr size_t kRoom = 8192;

    size_t find_fit(size_t from, size_t to) const;

    int16_t samples_[kRoom * 2] = {};
    float mono_[kRoom] = {};
    size_t size_ = 0;
    size_t next_ = 0;  // what would come next if nothing was changed
    double at_ = 0;    // where the next piece should be
};

}  // namespace player
