#include "player/player_ps4.h"

#include <orbis/AudioOut.h>
#include <orbis/Sysmodule.h>

#include <cstdio>
#include <cstring>

#include "app/log.h"

namespace player {
namespace {
constexpr size_t kHeapBytes = 384 * 1024 * 1024;
constexpr size_t kHeapAlign = 2 * 1024 * 1024;
// Cached and visible to the GPU: the decoder writes frames, the CPU reads them.
constexpr int kWriteBackOnion = 0;
constexpr int kProtCpuGpuReadWrite = 0x33;
constexpr uint64_t kStartTimeoutUs = 5 * 1000 * 1000;
constexpr uint64_t kInactiveUs = 500 * 1000;  // a shorter pause is not the end
constexpr int kBlock = 1024;  // samples per audio output call
constexpr int kAudioUser = 0xFF;  // system user
constexpr int kErrorAudioAlreadyInit = static_cast<int>(0x8026000E);

int align_up(int v, int a) { return (v + a - 1) / a * a; }
}  // namespace

bool Player::fail(const char* step, int code) {
    char text[160];
    std::snprintf(text, sizeof text, "%s failed (0x%08X)", step, static_cast<unsigned>(code));
    error_ = text;
    state_ = State::Failed;
    app::logf("player: %s", text);
    return false;
}

// --- Callbacks: run on the library's threads, so no malloc, stdio or logging.

void* Player::on_allocate(void* self, uint32_t align, uint32_t size) {
    auto* p = static_cast<Player*>(self);
    scePthreadMutexLock(&p->heap_mutex_);
    void* memory = p->heap_.allocate(align, size);
    ++p->allocations_;
    if (size > p->largest_) p->largest_ = size;
    scePthreadMutexUnlock(&p->heap_mutex_);
    return memory;
}

void Player::on_free(void* self, void* memory) {
    auto* p = static_cast<Player*>(self);
    if (!memory) return;
    scePthreadMutexLock(&p->heap_mutex_);
    if (!p->heap_.release(memory)) ++p->bad_frees_;
    scePthreadMutexUnlock(&p->heap_mutex_);
}

void Player::on_event(void* self, int32_t event, int32_t, void* data) {
    auto* p = static_cast<Player*>(self);
    const uint32_t n = p->event_count_++;
    if (n < kEventLog) p->events_[n] = event;
    if (event == abi::kEventReady) p->ready_ = true;
    if (event == abi::kEventStop) p->stop_event_ = true;
    if (event == abi::kEventWarning && data) p->warning_ = *static_cast<int32_t*>(data);
}

int32_t Player::on_file_open(void*, const char*) { return 0; }
int32_t Player::on_file_close(void*) { return 0; }

int32_t Player::on_file_read(void* self, uint8_t* out, uint64_t position, uint32_t size) {
    auto* p = static_cast<Player*>(self);
    ++p->reads_;
    if (size > p->largest_read_) p->largest_read_ = size;
    const int32_t n = p->bytes_->read(position, out, size);
    if (n < 0) ++p->failed_reads_;
    return n;
}

uint64_t Player::on_file_size(void* self) { return static_cast<Player*>(self)->bytes_->size(); }

// --- Life cycle

bool Player::init_heap() {
    if (!heap_memory_) {
        int rc = scePthreadMutexInit(&heap_mutex_, nullptr, "media heap");
        if (rc < 0) return fail("scePthreadMutexInit", rc);
        off_t physical = 0;
        rc = sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), kHeapBytes,
                                           kHeapAlign, kWriteBackOnion, &physical);
        if (rc < 0) return fail("sceKernelAllocateDirectMemory (media)", rc);
        void* memory = nullptr;
        rc = sceKernelMapDirectMemory(&memory, kHeapBytes, kProtCpuGpuReadWrite, 0, physical,
                                      kHeapAlign);
        if (rc < 0) {
            sceKernelReleaseDirectMemory(physical, kHeapBytes);
            return fail("sceKernelMapDirectMemory (media)", rc);
        }
        heap_memory_ = memory;
    }
    scePthreadMutexLock(&heap_mutex_);
    heap_.init(heap_memory_, kHeapBytes);
    allocations_ = largest_ = bad_frees_ = 0;
    scePthreadMutexUnlock(&heap_mutex_);
    return true;
}

bool Player::open(const Source& source) {
    close();
    error_.clear();
    paused_ = false;
    position_ = duration_ = 0;
    stats_ = {};
    ready_ = stop_event_ = false;
    inactive_since_ = 0;
    warning_ = 0;
    reads_ = largest_read_ = failed_reads_ = 0;
    bytes_ = source.bytes;
    open_timeout_us_ = uint64_t{source.open_timeout_ms} * 1000;
    channels_ = sample_rate_ = audio_blocks_ = audio_errors_ = 0;
    audio_error_ = 0;
    audio_overrun_ = 0;
    audio_start_ = 0;
    event_count_ = 0;

    int rc = sceSysmoduleLoadModule(ORBIS_SYSMODULE_AV_PLAYER);
    if (rc < 0) return fail("load libSceAvPlayer", rc);
    if (!init_heap()) return false;

    abi::InitData init = {};
    init.memory = {this, on_allocate, on_free, on_allocate, on_free};
    if (bytes_) init.file = {this, on_file_open, on_file_close, on_file_read, on_file_size};
    init.event = {this, on_event};
    init.base_priority = 700;
    init.video_frame_buffers = 4;
    init.auto_start = false;  // streams are selected explicitly once ready
    init.default_language = "eng";
    handle_ = abi::av_init(&init);
    if (!handle_) return fail("sceAvPlayerInit", 0);
    app::logf("player: initialised, opening %s%s", source.path.c_str(),
              bytes_ ? " through our own reader" : "");
    if (source.http_context >= 0) {
        abi::PostInitData post = {};
        post.http_context = static_cast<uint32_t>(source.http_context);
        post.ssl_context = static_cast<uint32_t>(source.ssl_context);
        const int result = abi::av_post_init(handle_, &post);
        app::logf("player: post init with HTTP contexts -> 0x%08X", static_cast<unsigned>(result));
    }

    rc = abi::av_add_source(handle_, source.path.c_str());
    app::logf("player: add source -> 0x%08X", static_cast<unsigned>(rc));
    if (rc < 0) return fail("sceAvPlayerAddSource", rc);
    opened_at_ = sceKernelGetProcessTime();
    state_ = State::Opening;
    return true;
}

void Player::close() {
    if (handle_ && bytes_) bytes_->cancel();  // the library may be waiting in a read
    if (audio_running_) {
        stop_audio_ = true;
        scePthreadJoin(audio_thread_, nullptr);
        audio_running_ = false;
    }
    if (handle_) {
        // Logged one by one: these calls may block, and the log shows where.
        app::logf("player: stopping at %lu ms, library %s", position_,
                  stop_event_ ? "already announced a stop" : "announced no stop");
        stats_.stop_result = abi::av_stop(handle_);
        app::logf("player: stop -> 0x%08X", static_cast<unsigned>(stats_.stop_result));
        stats_.close_result = abi::av_close(handle_);
        app::logf("player: close -> 0x%08X", static_cast<unsigned>(stats_.close_result));
        handle_ = nullptr;

        const uint32_t count = event_count_;
        std::string events;
        for (uint32_t i = 0; i < count && i < kEventLog; ++i) {
            char text[16];
            std::snprintf(text, sizeof text, " 0x%02X", static_cast<unsigned>(events_[i].load()));
            events += text;
        }
        app::logf("player: %u event(s):%s", count, events.c_str());
        const Stats s = stats();
        app::logf("player: heap peak %lu KB, still allocated %lu KB, %lu allocations, largest %lu KB,"
                  " %lu failed, %lu bad frees",
                  s.heap_peak >> 10, s.heap_live >> 10, s.heap_allocations, s.heap_largest >> 10,
                  s.heap_failures, s.heap_bad_frees);
        if (bytes_)
            app::logf("player: %u reads through our reader, largest %u bytes, %u failed", reads_.load(),
                      largest_read_.load(), failed_reads_.load());
        app::logf("abi: audio frame overrun %u byte(s)", audio_overrun_.load());
    }
    bytes_ = nullptr;
    state_ = State::Closed;
}

bool Player::start_streams() {
    const int count = abi::av_stream_count(handle_);
    app::logf("player: ready, %d stream(s)", count);
    if (count < 0) return fail("sceAvPlayerStreamCount", count);

    bool video = false, audio = false;
    for (int i = 0; i < count; ++i) {
        abi::StreamInfo info;
        abi::prepare(info);
        int rc = abi::av_stream_info(handle_, static_cast<uint32_t>(i), &info);
        if (rc < 0) return fail("sceAvPlayerGetStreamInfo", rc);
        app::log_hex("abi: stream info", &info, offsetof(abi::StreamInfo, guard));
        app::logf("abi: stream info overrun %u byte(s)", abi::overrun(info));
        const bool is_video = info.type == abi::kStreamVideo;
        const bool is_audio = info.type == abi::kStreamAudio;
        if (is_video)
            app::logf("player: stream %d video %ux%u, %lu ms", i, info.video.width,
                      info.video.height, info.duration_ms);
        else if (is_audio)
            app::logf("player: stream %d audio %u ch %u Hz, %lu ms", i, info.audio.channels,
                      info.audio.sample_rate, info.duration_ms);
        else
            app::logf("player: stream %d type %u ignored", i, info.type);
        if ((is_video && !video) || (is_audio && !audio)) {
            rc = abi::av_enable_stream(handle_, static_cast<uint32_t>(i));
            if (rc < 0) return fail("sceAvPlayerEnableStream", rc);
            (is_video ? video : audio) = true;
            if (info.duration_ms > duration_) duration_ = info.duration_ms;
        }
    }
    if (!video) return fail("no video stream", 0);

    int rc = abi::av_start(handle_);
    app::logf("player: start -> 0x%08X", static_cast<unsigned>(rc));
    if (rc < 0) return fail("sceAvPlayerStart", rc);
    if (audio) {
        stop_audio_ = false;
        rc = scePthreadCreate(&audio_thread_, nullptr, audio_main, this, "audio out");
        if (rc < 0) return fail("scePthreadCreate (audio)", rc);
        audio_running_ = true;
    }
    started_at_ = sceKernelGetProcessTime();
    state_ = State::Playing;
    return true;
}

bool Player::update(Nv12Image& image) {
    if (state_ == State::Opening) {
        if (ready_) {
            start_streams();
        } else if (sceKernelGetProcessTime() - opened_at_ > open_timeout_us_) {
            fail("waiting for the ready event", warning_);
        }
        return false;
    }
    if (state_ != State::Playing) return false;
    if (!abi::av_is_active(handle_)) {
        const uint64_t now = sceKernelGetProcessTime();
        if (stats_.video_frames == 0) {
            // It may need a moment after Start before it reports activity.
            if (now - started_at_ > kStartTimeoutUs) fail("no video frame after start", warning_);
        } else if (inactive_since_ == 0) {
            inactive_since_ = now;
            app::logf("player: inactive at %lu ms", position_);
        } else if (now - inactive_since_ > kInactiveUs) {
            state_ = State::Finished;  // or failed inside: callers compare the position
        }
        return false;
    }
    if (inactive_since_ != 0) {
        app::logf("player: active again");
        inactive_since_ = 0;
    }
    abi::prepare(frame_);
    if (!abi::av_get_video(handle_, &frame_) || !frame_.data) return false;
    position_ = frame_.timestamp_ms;

    if (stats_.video_frames == 0) {
        stats_.first_frame_ms = position_;
        app::log_hex("abi: video frame", &frame_, offsetof(abi::VideoFrame, guard));
        app::logf("abi: video frame overrun %u byte(s)", abi::overrun(frame_));
        app::logf("player: first frame %ux%u pitch %u crop l%u r%u t%u b%u, %u/%u bit, %s range",
                  frame_.width, frame_.height, frame_.pitch, frame_.crop_left, frame_.crop_right,
                  frame_.crop_top, frame_.crop_bottom, frame_.luma_bits, frame_.chroma_bits,
                  frame_.full_range ? "full" : "limited");
    }

    // Validate before touching pixels: the layout is reverse engineered.
    const uint32_t w = frame_.width, h = frame_.height;
    const uint32_t pitch = frame_.pitch ? frame_.pitch : w;
    if (w == 0 || h == 0 || w > 4096 || h > 2304 || pitch > 8192 || frame_.luma_bits > 8) {
        fail("unsupported frame layout", static_cast<int>(frame_.luma_bits));
        return false;
    }
    // Crop offsets are relative to the coded picture; `pitch` may exceed its
    // width and some versions count that padding in crop_right.
    const uint32_t left = frame_.crop_left & ~1u, top = frame_.crop_top & ~1u;
    uint32_t right = frame_.crop_right;
    if (pitch > w && right >= pitch - w) right -= pitch - w;
    if (left + right >= w || top + frame_.crop_bottom >= h) {
        fail("invalid frame crop", 0);
        return false;
    }
    if (left + (w - left - right) > pitch) {
        fail("invalid frame pitch", static_cast<int>(pitch));
        return false;
    }
    const size_t luma_rows = static_cast<size_t>(align_up(static_cast<int>(h), 16));
    image.pitch = static_cast<int>(pitch);
    image.width = static_cast<int>(w - left - right);
    image.height = static_cast<int>(h - top - frame_.crop_bottom);
    image.y = frame_.data + size_t{top} * pitch + left;
    image.uv = frame_.data + luma_rows * pitch + size_t{top / 2} * pitch + left;

    stats_.width = static_cast<uint32_t>(image.width);
    stats_.height = static_cast<uint32_t>(image.height);
    stats_.pitch = pitch;
    ++stats_.video_frames;
    return true;
}

void Player::set_paused(bool paused) {
    if (state_ != State::Playing || paused == paused_) return;
    const int rc = paused ? abi::av_pause(handle_) : abi::av_resume(handle_);
    app::logf("player: %s -> 0x%08X", paused ? "pause" : "resume", static_cast<unsigned>(rc));
    if (rc >= 0) paused_ = paused;
}

void Player::seek(uint64_t ms) {
    if (state_ != State::Playing) return;
    const int rc = abi::av_jump(handle_, ms);
    app::logf("player: seek to %lu ms -> 0x%08X", ms, static_cast<unsigned>(rc));
    if (rc >= 0) position_ = ms;
}

Player::Stats Player::stats() const {
    Stats s = stats_;
    s.reads = reads_;
    s.largest_read = largest_read_;
    s.channels = channels_;
    s.sample_rate = sample_rate_;
    s.audio_blocks = audio_blocks_;
    s.audio_errors = audio_errors_;
    s.warning = warning_ ? warning_.load() : audio_error_.load();
    if (heap_memory_) {  // the mutex exists from then on
        scePthreadMutexLock(&heap_mutex_);
        s.heap_peak = heap_.peak();
        s.heap_live = heap_.used();
        s.heap_failures = heap_.failures();
        s.heap_allocations = allocations_;
        s.heap_largest = largest_;
        s.heap_bad_frees = bad_frees_;
        scePthreadMutexUnlock(&heap_mutex_);
    }
    return s;
}

bool Player::sync_offset(int64_t& us) const {
    const int64_t audio_start = audio_start_;
    if (audio_start == 0) return false;
    const int64_t video_start = static_cast<int64_t>(sceKernelGetProcessTime()) -
                                static_cast<int64_t>(position_) * 1000;
    us = video_start - audio_start;
    return true;
}

// --- Audio thread: pulls PCM and feeds the 48 kHz stereo main port.

void* Player::audio_main(void* self) {
    static_cast<Player*>(self)->audio_loop();
    return nullptr;
}

void Player::audio_loop() {
    int rc = sceAudioOutInit();
    const auto report = [&](int code) {
        audio_error_ = code;
        ++audio_errors_;
    };
    if (rc < 0 && rc != kErrorAudioAlreadyInit) report(rc);
    const int port = sceAudioOutOpen(kAudioUser, ORBIS_AUDIO_OUT_PORT_TYPE_MAIN, 0, kBlock, 48000,
                                     ORBIS_AUDIO_OUT_PARAM_FORMAT_S16_STEREO);
    if (port < 0) report(port);

    int buffer = 0, filled = 0;
    int64_t block_time = 0;  // media time of the first sample in the block, us
    while (!stop_audio_) {
        abi::AudioFrame frame;
        abi::prepare(frame);
        // Always pull audio, even without a port: the player paces video by it.
        if (!abi::av_get_audio(handle_, &frame) || !frame.data) {
            sceKernelUsleep(2000);
            continue;
        }
        if (const uint32_t n = abi::overrun(frame); n > audio_overrun_) audio_overrun_ = n;
        const uint32_t channels = frame.audio.channels;
        channels_ = channels;
        sample_rate_ = frame.audio.sample_rate;
        if (port < 0) continue;
        if (channels == 0 || channels > 8 || frame.audio.sample_rate != 48000) {
            report(static_cast<int>(frame.audio.sample_rate));  // resampling comes in Phase 4
            continue;
        }
        const auto* in = reinterpret_cast<const int16_t*>(frame.data);
        const uint32_t samples = frame.audio.size / (channels * 2);
        for (uint32_t i = 0; i < samples && !stop_audio_; ++i, in += channels) {
            if (filled == 0)
                block_time = static_cast<int64_t>(frame.timestamp_ms) * 1000 +
                             int64_t{i} * 1000000 / 48000;
            pcm_[buffer][filled * 2] = in[0];
            pcm_[buffer][filled * 2 + 1] = in[channels > 1 ? 1 : 0];
            if (++filled < kBlock) continue;
            filled = 0;
            // Blocks until the previous buffer is consumed; the hardware still
            // reads this one afterwards, hence the rotation.
            rc = sceAudioOutOutput(port, pcm_[buffer]);
            buffer = (buffer + 1) % 3;
            if (rc < 0) {
                report(rc);
                continue;
            }
            ++audio_blocks_;
            // The call returned because the previous block ended: ours starts now.
            audio_start_ = static_cast<int64_t>(sceKernelGetProcessTime()) - block_time;
        }
    }
    if (port >= 0) {
        sceAudioOutOutput(port, nullptr);  // drain
        sceAudioOutClose(port);
    }
}

}  // namespace player
