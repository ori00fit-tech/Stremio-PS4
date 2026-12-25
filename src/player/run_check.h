// Decides whether a playback run proves the player works. Platform independent.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace player {

// Follows the difference between what is on screen and what is being heard.
class SyncMeter {
public:
    // Positive: the picture is late. Called once per displayed frame.
    void add(int64_t offset_us);
    uint32_t samples() const { return samples_; }
    double smoothed_ms() const { return smoothed_ / 1000; }
    // Largest smoothed difference, sign kept: single late frames average out,
    // a constant offset or a growing drift does not.
    double worst_ms() const { return worst_ / 1000; }

private:
    static constexpr uint32_t kWarmUp = 30;
    uint32_t samples_ = 0;
    double smoothed_ = 0, worst_ = 0;
};

struct Run {
    bool finished = false;     // the library became inactive; also happens on its own errors
    // Time of the last frame shown and length of the file: proof of the end.
    uint64_t last_frame_ms = 0, length_ms = 0;
    bool interrupted = false;  // the user stopped, paused or seeked
    std::string error;         // the player's own failure
    uint32_t frames = 0, expected_frames = 0;
    uint32_t audio_blocks = 0, expected_audio_blocks = 0;
    uint32_t audio_errors = 0;
    uint64_t longest_gap_us = 0;  // between two displayed frames
    SyncMeter sync;
    size_t failed_allocations = 0, bad_frees = 0;
    size_t unfreed_bytes = 0;  // after closing
    // The library announced a stop before we asked for one, as it does at the
    // end of a file. Stopping it again may then return an error.
    bool stopped_itself = false;
    int32_t stop_result = 0, close_result = 0;
};

enum class Verdict { Pass, Fail, Incomplete };

// Incomplete: nothing went wrong, but the run was not a full untouched one.
Verdict judge(const Run& run, std::vector<std::string>& problems);

}  // namespace player
