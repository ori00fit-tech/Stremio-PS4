// What the application needs from a player, whichever engine does the work.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "player/byte_source.h"
#include "player/yuv.h"

namespace player {

// Opens the addresses a stream consists of: one for a file, many for HLS.
class MediaIo {
public:
    virtual ~MediaIo() = default;
    // Returns nullptr on failure. Called on the player's own thread.
    virtual std::unique_ptr<ByteSource> open(const std::string& address) = 0;
    // Ends a running open() early and refuses later ones. From any thread.
    virtual void cancel() = 0;
};

struct Source {
    std::string path;             // local path or address; its extension selects the format
    ByteSource* bytes = nullptr;  // AvPlayer reads through it when set; must outlive close()
    MediaIo* io = nullptr;        // our engine reads through it; must outlive close()
    uint32_t open_timeout_ms = 15000;
};

class VideoPlayer {
public:
    enum class State { Closed, Opening, Playing, Finished, Failed };

    struct Stats {
        uint32_t width = 0, height = 0, pitch = 0;
        uint32_t channels = 0, sample_rate = 0;
        uint32_t video_frames = 0;
        uint32_t dropped_frames = 0;  // decoded too late to be shown
        uint32_t stalls = 0;          // times playback stopped to wait for data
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

    virtual ~VideoPlayer() = default;

    // Starts opening `source`. On failure the state is Failed and error() explains.
    virtual bool open(const Source& source) = 0;
    virtual void close() = 0;
    // Advances the state machine. Returns true when `image` holds a new frame,
    // valid until the next call.
    virtual bool update(Nv12Image& image) = 0;

    virtual State state() const = 0;
    virtual std::string error() const = 0;
    virtual bool paused() const = 0;
    virtual void set_paused(bool paused) = 0;
    virtual void seek(uint64_t ms) = 0;
    virtual uint64_t position_ms() const = 0;
    virtual uint64_t duration_ms() const = 0;
    virtual Stats stats() const = 0;
    // Difference between the frame on screen now and the sound playing now.
    // Positive: the picture is late. False until sound is playing. Compares
    // timestamps: excludes delays added by the TV.
    virtual bool sync_offset(int64_t& us) const = 0;
};

}  // namespace player
