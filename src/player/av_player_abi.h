// Typed declarations for libSceAvPlayer. OpenOrbis exports the symbols but
// declares them without parameters. Layouts follow what the shadPS4 project
// documents (src/core/libraries/avplayer/avplayer.h); they are reverse
// engineered, so results on real hardware are what counts.
//
// The functions get C++ names bound to the real symbols, which avoids
// conflicting with <orbis/AvPlayer.h>.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace player::abi {

struct Handle;  // opaque

struct MemoryCallbacks {
    void* user;
    void* (*allocate)(void* user, uint32_t align, uint32_t size);
    void (*deallocate)(void* user, void* p);
    void* (*allocate_texture)(void* user, uint32_t align, uint32_t size);
    void (*deallocate_texture)(void* user, void* p);
};

struct FileCallbacks {
    void* user;
    int32_t (*open)(void* user, const char* name);
    int32_t (*close)(void* user);
    int32_t (*read_offset)(void* user, uint8_t* buffer, uint64_t position, uint32_t length);
    uint64_t (*size)(void* user);
};

enum Event : int32_t {
    kEventStop = 0x01,
    kEventReady = 0x02,
    kEventPlay = 0x03,
    kEventPause = 0x04,
    kEventBuffering = 0x05,
    kEventTimedText = 0x10,
    kEventWarning = 0x20,
    kEventEncryption = 0x30,
    kEventDrmError = 0x40,
};

struct EventCallbacks {
    void* user;
    void (*callback)(void* user, int32_t event, int32_t source, void* data);
};

struct InitData {
    MemoryCallbacks memory;
    FileCallbacks file;
    EventCallbacks event;
    int32_t debug_level;
    uint32_t base_priority;
    int32_t video_frame_buffers;
    bool auto_start;
    uint8_t reserved[3];
    const char* default_language;
};
static_assert(sizeof(InitData) == 120);
static_assert(offsetof(InitData, default_language) == 112);

// Optional second step after Init. Zero means default everywhere; we only hand
// over HTTP contexts, so that the library can open https:// addresses.
struct PostInitData {
    uint32_t demux_buffer_size;
    uint8_t video_decoder[32], audio_decoder[32];
    uint32_t http_context, ssl_context;
    uint8_t reserved[56];
};
static_assert(sizeof(PostInitData) == 132 && offsetof(PostInitData, http_context) == 68);

enum StreamType : uint32_t { kStreamVideo = 0, kStreamAudio = 1, kStreamText = 2 };

struct AudioDetails {
    uint16_t channels;
    uint8_t reserved[2];
    uint32_t sample_rate;
    uint32_t size;  // bytes of PCM in a frame
    char language[4];
};

struct VideoDetails {
    uint32_t width, height;
    float aspect_ratio;
    char language[4];
};

struct StreamInfo {
    uint32_t type;
    uint8_t reserved[4];
    union {
        AudioDetails audio;
        VideoDetails video;
    };
    uint64_t duration_ms;
    uint64_t start_ms;
    uint8_t guard[88];  // ours: room in case a firmware writes a longer struct
};
static_assert(offsetof(StreamInfo, duration_ms) == 24);

struct AudioFrame {
    uint8_t* data;  // interleaved signed 16-bit PCM
    uint8_t reserved[4];
    uint64_t timestamp_ms;
    AudioDetails audio;
    uint8_t guard[88];
};
static_assert(offsetof(AudioFrame, timestamp_ms) == 16 && offsetof(AudioFrame, audio) == 24);

struct VideoFrame {  // the "Ex" layout
    uint8_t* data;   // NV12
    uint8_t reserved[4];
    uint64_t timestamp_ms;
    uint32_t width, height;
    float aspect_ratio;
    char language[4];
    uint32_t framerate;
    uint32_t crop_left, crop_right, crop_top, crop_bottom;
    uint32_t pitch;
    uint8_t luma_bits, chroma_bits;
    bool full_range;
    uint8_t reserved2[37];
    uint8_t guard[88];
};
static_assert(offsetof(VideoFrame, width) == 24 && offsetof(VideoFrame, pitch) == 60);
static_assert(offsetof(VideoFrame, guard) == 104);

// Clears a structure before the library fills it and marks the guard area.
template <typename T>
void prepare(T& t) {
    std::memset(static_cast<void*>(&t), 0, offsetof(T, guard));
    std::memset(t.guard, 0xA5, sizeof t.guard);
}
// Bytes the library wrote past the size we believe the structure has.
// Anything but 0 means our layout is wrong for this firmware.
template <typename T>
uint32_t overrun(const T& t) {
    uint32_t n = sizeof t.guard;
    while (n > 0 && t.guard[n - 1] == 0xA5) --n;
    return n;
}

extern "C" {
Handle* av_init(InitData*) __asm__("sceAvPlayerInit");
int32_t av_post_init(Handle*, PostInitData*) __asm__("sceAvPlayerPostInit");
int32_t av_add_source(Handle*, const char*) __asm__("sceAvPlayerAddSource");
int32_t av_stream_count(Handle*) __asm__("sceAvPlayerStreamCount");
int32_t av_stream_info(Handle*, uint32_t, StreamInfo*) __asm__("sceAvPlayerGetStreamInfo");
int32_t av_enable_stream(Handle*, uint32_t) __asm__("sceAvPlayerEnableStream");
int32_t av_start(Handle*) __asm__("sceAvPlayerStart");
int32_t av_stop(Handle*) __asm__("sceAvPlayerStop");
int32_t av_close(Handle*) __asm__("sceAvPlayerClose");
int32_t av_pause(Handle*) __asm__("sceAvPlayerPause");
int32_t av_resume(Handle*) __asm__("sceAvPlayerResume");
int32_t av_jump(Handle*, uint64_t ms) __asm__("sceAvPlayerJumpToTime");
uint64_t av_current_time(Handle*) __asm__("sceAvPlayerCurrentTime");
bool av_is_active(Handle*) __asm__("sceAvPlayerIsActive");
bool av_get_audio(Handle*, AudioFrame*) __asm__("sceAvPlayerGetAudioData");
bool av_get_video(Handle*, VideoFrame*) __asm__("sceAvPlayerGetVideoDataEx");
}

}  // namespace player::abi
