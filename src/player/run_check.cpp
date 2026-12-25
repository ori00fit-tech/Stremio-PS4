#include "player/run_check.h"

#include <cmath>
#include <cstdio>

namespace player {
namespace {
constexpr double kMinCoverage = 0.95;
constexpr double kMaxSyncMs = 100;  // clearly visible beyond this
constexpr uint64_t kMaxGapUs = 200 * 1000;
constexpr uint64_t kEndToleranceMs = 200;

template <typename... Args>
std::string format(const char* f, Args... args) {
    char text[160];
    std::snprintf(text, sizeof text, f, args...);
    return text;
}
}  // namespace

void SyncMeter::add(int64_t offset_us) {
    const double value = static_cast<double>(offset_us);
    // A plain average first, then a moving one over roughly the last 30 frames.
    ++samples_;
    smoothed_ += (value - smoothed_) / (samples_ < kWarmUp ? samples_ : kWarmUp);
    if (samples_ >= kWarmUp && std::fabs(smoothed_) > std::fabs(worst_)) worst_ = smoothed_;
}

Verdict judge(const Run& run, std::vector<std::string>& problems) {
    problems.clear();
    const auto add = [&](std::string text) { problems.push_back(std::move(text)); };

    if (!run.error.empty()) add(run.error);
    if (run.audio_errors) add(format("%u audio errors", run.audio_errors));
    if (run.failed_allocations)
        add(format("%lu failed allocations", static_cast<unsigned long>(run.failed_allocations)));
    if (run.bad_frees) add(format("%lu bad frees", static_cast<unsigned long>(run.bad_frees)));
    if (run.unfreed_bytes)
        add(format("%lu KB never freed", static_cast<unsigned long>((run.unfreed_bytes + 1023) / 1024)));
    if (run.stop_result < 0)
        add(format("sceAvPlayerStop 0x%08X", static_cast<unsigned>(run.stop_result)));
    if (run.close_result < 0)
        add(format("sceAvPlayerClose 0x%08X", static_cast<unsigned>(run.close_result)));
    // The rest needs a whole run without pauses or seeks.
    if (run.interrupted) return problems.empty() ? Verdict::Incomplete : Verdict::Fail;

    if (run.error.empty() &&
        (!run.finished || run.last_frame_ms - run.first_frame_ms + kEndToleranceMs < run.length_ms))
        add(format("ended after %.1f of %.1f s",
                   static_cast<double>(run.last_frame_ms - run.first_frame_ms) / 1000,
                   static_cast<double>(run.length_ms) / 1000));
    if (run.frames < run.expected_frames * kMinCoverage)
        add(format("only %u of %u frames shown", run.frames, run.expected_frames));
    if (run.audio_blocks < run.expected_audio_blocks * kMinCoverage)
        add(format("only %u of %u audio blocks played", run.audio_blocks,
                   run.expected_audio_blocks));
    if (run.longest_gap_us > kMaxGapUs)
        add(format("picture froze for %lu ms", static_cast<unsigned long>(run.longest_gap_us / 1000)));
    if (run.sync.samples() < run.expected_frames / 2)
        add(format("sync measured on only %u frames", run.sync.samples()));
    else if (std::fabs(run.sync.worst_ms()) > kMaxSyncMs)
        add(format("picture and sound %.0f ms apart", run.sync.worst_ms()));
    return problems.empty() ? Verdict::Pass : Verdict::Fail;
}

}  // namespace player
