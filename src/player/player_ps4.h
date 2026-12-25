// Media playback through the console's own libSceAvPlayer (hardware H.264).
#pragma once

#include <orbis/libkernel.h>

#include <atomic>
#include <cstdint>
#include <string>

#include "player/av_player_abi.h"
#include "player/byte_source.h"
#include "player/media_heap.h"
#include "player/yuv.h"

namespace player {

struct Source {
    std::string path;             // local path or URL; its extension selects the format
    ByteSource* bytes = nullptr;  // when set, the library reads through it; must outlive close()
    int http_context = -1, ssl_context = -1;  // when set, the library may use them for URLs
    uint32_t open_timeout_ms = 15000;
};

class Player {
public:
    enum class State { Closed, Opening, Playing, Finished, Failed };

    struct Stats {
        uint32_t width = 0, height = 0, pitch = 0;
        uint32_t channels = 0, sample_rate = 0;
        uint32_t video_frames = 0;
        uint64_t first_frame_ms = 0;
        uint32_t reads = 0, largest_read = 0;  // through Source::bytes
        uint32_t audio_blocks = 0;  // 1024-sample blocks accepted by the audio port
        uint32_t audio_errors = 0;
        int32_t warning = 0;        // last warning code reported by the library
        // Media heap. `heap_live` after close() is memory the library never freed.
        size_t heap_peak = 0, heap_live = 0, heap_failures = 0, heap_allocations = 0,
               heap_bad_frees = 0;
        size_t heap_largest = 0;
        int32_t stop_result = 0, close_result = 0;
    };

    ~Player() { close(); }

    // Starts opening `source`. On failure the state is Failed and error() explains.
    bool open(const Source& source);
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
    // Difference between the frame on screen now and the sound playing now.
    // Positive: the picture is late. False until sound is playing. Compares
    // timestamps: excludes delays added by the TV and the MP4 edit lists, which
    // the library ignores.
    bool sync_offset(int64_t& us) const;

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
