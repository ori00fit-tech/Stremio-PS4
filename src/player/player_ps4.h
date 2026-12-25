// Media playback through the console's own libSceAvPlayer (hardware H.264).
#pragma once

#include <orbis/libkernel.h>

#include <atomic>
#include <cstdint>
#include <string>

#include "player/av_player_abi.h"
#include "player/media_heap.h"
#include "player/yuv.h"

namespace player {

class Player {
public:
    enum class State { Closed, Opening, Playing, Finished, Failed };

    struct Stats {
        uint32_t width = 0, height = 0, pitch = 0;
        uint32_t channels = 0, sample_rate = 0;
        uint32_t video_frames = 0;
        uint32_t audio_blocks = 0;  // 1024-sample blocks accepted by the audio port
        uint32_t audio_errors = 0;
        int32_t warning = 0;        // last warning code reported by the library
        size_t heap_peak = 0, heap_failures = 0;
    };

    ~Player() { close(); }

    // Starts opening `path`. On failure the state is Failed and error() explains.
    bool open(const std::string& path);
    void close();
    // Advances the state machine. Returns true when `image` holds a new frame,
    // valid until the next call.
    bool update(Nv12Image& image);

    State state() const { return state_; }
    const std::string& error() const { return error_; }
    bool paused() const { return paused_; }
    void set_paused(bool paused);
    void seek(uint64_t ms);
    uint64_t position_ms() const { return position_; }
    uint64_t duration_ms() const { return duration_; }
    Stats stats() const;

private:
    bool fail(const char* step, int code);
    bool init_heap();
    bool start_streams();
    static void* on_allocate(void* self, uint32_t align, uint32_t size);
    static void on_free(void* self, void* p);
    static void on_event(void* self, int32_t event, int32_t source, void* data);
    static void* audio_main(void* self);
    void audio_loop();

    abi::Handle* handle_ = nullptr;
    State state_ = State::Closed;
    std::string error_;
    bool paused_ = false;
    uint64_t opened_at_ = 0, started_at_ = 0, position_ = 0, duration_ = 0;
    abi::VideoFrame frame_ = {};
    Stats stats_;

    // Shared with the library's threads and the audio thread.
    std::atomic<bool> ready_{false}, stop_audio_{false};
    std::atomic<int32_t> warning_{0};
    std::atomic<uint32_t> channels_{0}, sample_rate_{0}, audio_blocks_{0}, audio_errors_{0};
    std::atomic<int32_t> audio_error_{0};

    OrbisPthread audio_thread_ = {};
    bool audio_running_ = false;
    OrbisPthreadMutex heap_mutex_ = {};
    MediaHeap heap_;
    void* heap_memory_ = nullptr;
    int16_t pcm_[3][1024 * 2] = {};
};

}  // namespace player
