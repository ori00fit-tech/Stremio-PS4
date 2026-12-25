// Media playback through the console's own libSceAvPlayer (hardware H.264).
#pragma once

#include <orbis/libkernel.h>

#include <atomic>
#include <cstdint>
#include <string>

#include "player/av_player_abi.h"
#include "player/media_heap.h"
#include "player/video_player.h"

namespace player {

class Player : public VideoPlayer {
public:
    ~Player() override { close(); }

    bool open(const Source& source) override;
    void close() override;
    bool update(Nv12Image& image) override;

    State state() const override { return state_; }
    std::string error() const override { return error_; }
    bool paused() const override { return paused_; }
    void set_paused(bool paused) override;
    void seek(uint64_t ms) override;
    uint64_t position_ms() const override { return position_; }
    uint64_t duration_ms() const override { return duration_; }
    Stats stats() const override;
    // The library ignores MP4 edit lists; the difference does not include that.
    bool sync_offset(int64_t& us) const override;

private:
    bool fail(const char* step, int code);
    bool init_heap();
    bool start_streams();
    static void* on_allocate(void* self, uint32_t align, uint32_t size);
    static void on_free(void* self, void* p);
    static void on_event(void* self, int32_t event, int32_t source, void* data);
    static int32_t on_file_open(void* self, const char* name);
    static int32_t on_file_close(void* self);
    static int32_t on_file_read(void* self, uint8_t* out, uint64_t position, uint32_t size);
    static uint64_t on_file_size(void* self);
    static void* audio_main(void* self);
    void audio_loop();

    abi::Handle* handle_ = nullptr;
    State state_ = State::Closed;
    std::string error_;
    ByteSource* bytes_ = nullptr;
    uint64_t open_timeout_us_ = 0;
    bool paused_ = false;
    uint64_t opened_at_ = 0, started_at_ = 0, inactive_since_ = 0, position_ = 0, duration_ = 0;
    abi::VideoFrame frame_ = {};
    Stats stats_;

    // Shared with the library's threads and the audio thread.
    std::atomic<bool> ready_{false}, stop_audio_{false}, stop_event_{false};
    std::atomic<int32_t> warning_{0};
    std::atomic<uint32_t> reads_{0}, largest_read_{0}, failed_reads_{0};
    std::atomic<uint32_t> channels_{0}, sample_rate_{0}, audio_blocks_{0}, audio_errors_{0};
    std::atomic<int32_t> audio_error_{0};
    std::atomic<uint32_t> audio_overrun_{0};
    std::atomic<int64_t> audio_start_{0};  // process time at which media time 0 was heard
    static constexpr uint32_t kEventLog = 16;
    std::atomic<int32_t> events_[kEventLog] = {};
    std::atomic<uint32_t> event_count_{0};

    OrbisPthread audio_thread_ = {};
    bool audio_running_ = false;
    // Guards heap_ and the counters below it.
    mutable OrbisPthreadMutex heap_mutex_ = {};
    MediaHeap heap_;
    size_t allocations_ = 0, largest_ = 0, bad_frees_ = 0;
    void* heap_memory_ = nullptr;
    int16_t pcm_[3][1024 * 2] = {};
};

}  // namespace player
