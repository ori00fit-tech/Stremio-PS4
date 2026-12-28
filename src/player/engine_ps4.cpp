#include "player/engine_ps4.h"

#include <orbis/AudioOut.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "app/log.h"

namespace player {
namespace {
constexpr int kRate = 48000, kBlock = Stretch::kStep;
// Usually about 8 seconds are in there. Some files have their sound far before the pictures.
constexpr size_t kSoundRoom = 30 * kRate;            // samples
constexpr int64_t kPicturesEndedUs = 20 * 1000 * 1000;  // so much sound and no picture: there is none
constexpr int64_t kBufferUs = 8 * 1000 * 1000;       // read ahead of playback
constexpr int64_t kFarBufferUs = 22 * 1000 * 1000;   // below kSoundRoom
constexpr size_t kMaxPacketBytes = 48 * 1024 * 1024;
// Needed to start or go on. A request can take a second on the console, and right
// after opening there is nothing else to play meanwhile.
constexpr int64_t kStartUs = 2 * 1000 * 1000;
constexpr size_t kReady = 4;                         // decoded pictures kept ahead
constexpr int64_t kDecodeSliceUs = 8 * 1000;         // per update()
constexpr int64_t kLeadUs = 12 * 1000;               // conversion and waiting for the TV
constexpr int64_t kTimeSlackUs = 20 * 1000;          // rounding in container timestamps
constexpr int64_t kTimeJumpUs = 10 * 1000 * 1000;    // the file's clock was reset
// The decoder takes unsigned times, and sound may begin before the pictures.
constexpr int64_t kPtsOffset = 1000 * 1000;
constexpr int64_t kShortestRestUs = 10 * 1000 * 1000;  // worth starting for
constexpr int kMaxBadPictures = 30;                  // in a row
constexpr int kMaxRecoveries = 3;                     // of the decoder, at one place
constexpr int64_t kRecoveredUs = 10 * 1000 * 1000;   // played since: it was worth it
constexpr int kPortFailures = 10, kPortRetry = 50;   // blocks
constexpr size_t kReaderStack = 1024 * 1024;
constexpr int kAudioUser = 0xFF;  // system user
constexpr int kErrorAudioAlreadyInit = static_cast<int>(0x8026000E);

int64_t now_us() { return static_cast<int64_t>(sceKernelGetProcessTime()); }
int64_t samples_us(size_t n) { return static_cast<int64_t>(n) * 1000000 / kRate; }
}  // namespace

struct Engine::Lock {
    explicit Lock(const Engine& e) : mutex(&e.mutex_) { scePthreadMutexLock(mutex); }
    ~Lock() { scePthreadMutexUnlock(mutex); }
    Lock(const Lock&) = delete;
    Lock& operator=(const Lock&) = delete;
    OrbisPthreadMutex* mutex;
};

Engine::Engine() { scePthreadMutexInit(&mutex_, nullptr, "engine"); }

Engine::~Engine() {
    close();
    scePthreadMutexDestroy(&mutex_);
}

bool Engine::fail(const std::string& what) {
    error_ = what;
    state_ = State::Failed;
    app::logf("engine: %s", what.c_str());
    return false;
}

bool Engine::open(const Source& source) {
    close();
    error_.clear();
    address_ = source.path;
    io_ = source.io;
    info_ = {};
    stats_ = {};
    position_us_ = 0;
    decoder_open_ = flushed_ = paused_ = false;
    show_next_ = true;
    stalled_at_us_ = 0;
    bad_pictures_ = recoveries_ = 0;
    recovered_at_us_ = decode_from_us_ = 0;
    opened_ = end_ = read_failed_ = sound_started_ = full_ = false;
    stalled_ = true;
    clock_start_us_ = 0;
    speed_ = kNormalSpeed;
    seek_target_us_ = static_cast<int64_t>(source.start_ms) * 1000;
    choose_sound_ = source.choose_sound;
    choose_subtitles_ = source.choose_subtitles;
    spare_subtitles_ = source.spare_subtitles;
    far_ahead_ = false;
    stalls_ = logged_stalls_ = 0;
    serial_ = 0;
    audio_choice_ = subtitle_choice_ = want_audio_ = want_subtitles_ = -1;
    has_sound_ = false;
    cues_.clear();
    audio_blocks_ = audio_errors_ = 0;
    audio_error_ = 0;
    stop_ = false;
    sound_.resize(kSoundRoom * 2);
    if (!io_) return fail("no input");

    app::logf("engine: opening %s", address_.c_str());
    opened_at_ = sceKernelGetProcessTime();
    open_timeout_us_ = uint64_t{source.open_timeout_ms} * 1000;
    OrbisPthreadAttr attributes;
    scePthreadAttrInit(&attributes);
    scePthreadAttrSetstacksize(&attributes, kReaderStack);
    const int rc = scePthreadCreate(&reader_, &attributes, reader_main, this, "reader");
    scePthreadAttrDestroy(&attributes);
    if (rc < 0) return fail("cannot start the reader thread");
    reader_running_ = true;
    state_ = State::Opening;
    return true;
}

void Engine::close() {
    stop_ = true;
    if (io_ && reader_running_) io_->cancel();
    if (reader_running_) scePthreadJoin(reader_, nullptr);
    if (audio_running_) scePthreadJoin(audio_thread_, nullptr);
    if (reader_running_)
        app::logf("engine: closed at %lu ms, %u pictures, %u dropped, %u stalls, %u sound blocks, "
                  "%u sound errors (0x%08X), %u damaged sound packets, %u damaged pictures",
                  position_ms(), stats_.video_frames, stats_.dropped_frames, stalls_, audio_blocks_.load(),
                  audio_errors_.load(), static_cast<unsigned>(audio_error_.load()),
                  demuxer_.damaged_audio_packets(), demuxer_.damaged_pictures());
    reader_running_ = audio_running_ = false;
    drop_pictures();
    decoder_.close();
    decoder_open_ = false;
    packets_.clear();
    packet_bytes_ = 0;
    sound_at_ = sound_count_ = silence_ = 0;
    demuxer_.close();
    io_ = nullptr;
    state_ = State::Closed;
}

// Forgets everything decoded or announced; the queue itself is left alone.
void Engine::drop_pictures() {
    ready_.clear();
    shown_ = {};
    order_ = FrameOrder();
    announced_ = 0;
    frames_.assign(Videodec2::kBuffers, {});
}

// --- Reader thread

void* Engine::reader_main(void* self) {
    static_cast<Engine*>(self)->reader_loop();
    return nullptr;
}

void Engine::reader_loop() {
    const auto give_up = [&](const std::string& why) {
        Lock lock(*this);
        read_error_ = why;
        read_failed_ = end_ = true;
    };
    if (!demuxer_.open(*io_, address_, &stop_)) return give_up(demuxer_.error());
    const int usual = demuxer_.info().audio_track;
    if (const int wanted = choose_sound_ ? choose_sound_(demuxer_.info().audio, usual) : usual; wanted != usual)
        if (!demuxer_.start_with(wanted)) demuxer_.start_with(usual);
    bool has_audio = demuxer_.info().has_audio;
    int audio = demuxer_.info().audio_track, subtitles = choose_subtitles_ ? choose_subtitles_(demuxer_.info().subtitles) : -1;
    const bool shown = subtitles >= 0;
    if (!shown && spare_subtitles_) subtitles = spare_subtitles_(demuxer_.info().subtitles);  // not worth reading again for
    if (subtitles >= 0) demuxer_.select(audio, subtitles);
    int64_t start = seek_target_us_;  // the other threads do not use it before opened_
    if (start > static_cast<int64_t>(demuxer_.info().duration_us) - kShortestRestUs) start = 0;
    // What was read while opening does not have the sound of another track.
    // With late sound that of a little earlier is needed.
    const auto from = [this](int64_t time) {
        Lock lock(*this);
        return std::max<int64_t>(0, time - std::max<int64_t>(0, sound_delay_us_));
    };
    if ((start > 0 || audio != usual || shown) && !demuxer_.seek(from(start))) return give_up(demuxer_.error());
    if (seek_target_us_ > 0) app::logf("engine: starting at %ld ms", start / 1000);
    {
        Lock lock(*this);
        seek_target_us_ = start;
        want_subtitles_ = subtitles;
        opened_ = true;
    }
    uint32_t serial = 0;
    VideoPacket packet;
    AudioChunk chunk;
    Cue cue;
    while (!stop_) {
        bool seek = false, select = false, wait;
        int64_t target = 0;
        {
            Lock lock(*this);
            if (serial != serial_) {
                serial = serial_;
                target = seek_target_us_;
                seek = true;
                select = audio != want_audio_ || subtitles != want_subtitles_;
                audio = want_audio_;
                subtitles = want_subtitles_;
            }
            const int64_t video_us = packets_.empty() ? 0 : packets_.back().time_us - packets_.front().time_us;
            const int64_t enough = far_ahead_ ? kFarBufferUs : kBufferUs;
            full_ = packet_bytes_ > kMaxPacketBytes ||
                    (video_us > enough && (!has_audio || samples_us(sound_count_) > enough));
            wait = !seek && (end_ || full_);
        }
        if (select) {
            demuxer_.select(audio, subtitles);
            has_audio = demuxer_.info().has_audio;
            Lock lock(*this);
            has_sound_ = has_audio;
        }
        if (seek && !demuxer_.seek(from(target))) return give_up(demuxer_.error());
        if (wait) {
            sceKernelUsleep(5000);
            continue;
        }
        switch (demuxer_.read(packet, chunk, cue)) {
            case Demuxer::Read::Video: {
                Lock lock(*this);
                if (serial != serial_) break;
                packet_bytes_ += packet.data.size();
                packets_.push_back(std::move(packet));
                break;
            }
            case Demuxer::Read::Audio: queue_audio(chunk, serial); break;
            case Demuxer::Read::Subtitle: {
                Lock lock(*this);
                if (serial != serial_) break;
                add_cue(cues_, std::move(cue));
                ++cue_version_;
                break;
            }
            case Demuxer::Read::Nothing: break;
            case Demuxer::Read::End: {
                Lock lock(*this);
                if (serial == serial_) end_ = true;
                break;
            }
            case Demuxer::Read::Error: return give_up(demuxer_.error());
        }
    }
}

// Appends the sound without gaps or overlaps, so that the time of every sample
// follows from its place in the ring.
void Engine::queue_audio(AudioChunk& chunk, uint32_t serial) {
    size_t count = chunk.samples.size() / 2, skip = 0, silence = 0;
    {
        Lock lock(*this);
        if (serial != serial_) return;
        if (!sound_started_) {
            const int64_t from = seek_target_us_ - sound_delay_us_;  // what is heard with the first picture
            if (chunk.time_us + samples_us(count) <= from) return;
            if (chunk.time_us < from) skip = static_cast<size_t>((from - chunk.time_us) * kRate / 1000000);
            sound_time_us_ = chunk.time_us + samples_us(skip);
            const int64_t missing = sound_time_us_ - from;
            silence_ = missing > 0 && missing < kTimeJumpUs ? static_cast<size_t>(missing * kRate / 1000000) : 0;
            sound_started_ = true;
        } else {
            const int64_t gap = chunk.time_us - (sound_time_us_ + samples_us(sound_count_));
            if (gap > kTimeSlackUs && gap < kTimeJumpUs) silence = static_cast<size_t>(gap * kRate / 1000000);
            if (gap < -kTimeSlackUs && gap > -kTimeJumpUs) skip = static_cast<size_t>(-gap * kRate / 1000000);
        }
    }
    if (skip >= count) return;
    const int16_t* from = &chunk.samples[skip * 2];
    count -= skip;
    while (count > 0 && !stop_) {
        {
            Lock lock(*this);
            if (serial != serial_) return;
            for (size_t n = std::min(silence + count, kSoundRoom - sound_count_); n > 0; --n) {
                int16_t* to = &sound_[(sound_at_ + sound_count_) % kSoundRoom * 2];
                if (silence > 0) {
                    to[0] = to[1] = 0;
                    --silence;
                } else {
                    to[0] = from[0];
                    to[1] = from[1];
                    from += 2;
                    --count;
                }
                ++sound_count_;
            }
            full_ = count > 0;
        }
        if (count > 0) sceKernelUsleep(5000);
    }
}

// --- Sound thread. No allocations: it must never wait for another thread's.

void* Engine::audio_main(void* self) {
    static_cast<Engine*>(self)->audio_loop();
    return nullptr;
}

void Engine::audio_loop() {
    const auto report = [&](int code) {
        audio_error_ = code;
        ++audio_errors_;
    };
    // Threads of one priority get no time slices, so go just ahead of the busy ones.
    int32_t priority = 0;
    if (scePthreadGetprio(scePthreadSelf(), &priority) >= 0) scePthreadSetprio(scePthreadSelf(), priority - 10);
    int rc = sceAudioOutInit();
    if (rc < 0 && rc != kErrorAudioAlreadyInit) report(rc);
    int port = -1, failed = 0;  // blocks since it last worked
    const auto open_port = [&] {
        port = sceAudioOutOpen(kAudioUser, ORBIS_AUDIO_OUT_PORT_TYPE_MAIN, 0, kBlock, kRate,
                               ORBIS_AUDIO_OUT_PARAM_FORMAT_S16_STEREO);
        failed = 0;
        if (port < 0) report(port);
    };
    const auto close_port = [&] {
        sceAudioOutOutput(port, nullptr);  // drain
        sceAudioOutClose(port);
        port = -1;
    };
    open_port();

    int buffer = 0;
    uint32_t stretched = 0;  // serial of the sound in there
    stretch_.reset();
    while (!stop_) {
        int64_t time = 0;
        int speed = kNormalSpeed;
        uint32_t serial = 0;
        bool play = false;
        {
            Lock lock(*this);
            if (!paused_ && !stalled_) {
                if (stretched != serial_) stretch_.reset();  // what it holds is from before a jump
                stretched = serial_;
                speed = speed_;
                const size_t missing = stretch_.missing(speed);
                if (silence_ + sound_count_ >= missing || (end_ && sound_count_ > 0)) {
                    const size_t still = std::min(silence_, missing), n = std::min(sound_count_, missing - still);
                    stretch_.add(nullptr, still);
                    const size_t straight = std::min(n, kSoundRoom - sound_at_);
                    stretch_.add(&sound_[sound_at_ * 2], straight);
                    stretch_.add(&sound_[0], n - straight);
                    silence_ -= still;
                    sound_at_ = (sound_at_ + n) % kSoundRoom;
                    sound_count_ -= n;
                    sound_time_us_ += samples_us(n);
                    time = sound_time_us_ - samples_us(silence_) + sound_delay_us_ - static_cast<int64_t>(stretch_.behind() * 1e6 / kRate);
                    const size_t after = missing - still - n;  // the sound has ended
                    if (after) stretch_.add(nullptr, after);
                    serial = serial_;
                    play = true;
                } else if (!end_ && has_sound_) {
                    stalled_ = true;
                    clock_start_us_ = 0;
                    ++stalls_;
                }
            }
        }
        if (!play) {
            sceKernelUsleep(2000);
            continue;
        }
        stretch_.step(speed, block_[buffer]);
        if (port >= 0) {
            // Blocks until the previous buffer is consumed; the hardware still
            // reads this one afterwards, hence the rotation.
            rc = sceAudioOutOutput(port, block_[buffer]);
            if (rc < 0) {
                // It did not wait. Without this the film would run as fast as it can.
                report(rc);
                sceKernelUsleep(static_cast<uint32_t>(samples_us(kBlock)));
                if (++failed == kPortFailures) close_port();
            } else {
                ++audio_blocks_;
                failed = 0;
            }
            buffer = (buffer + 1) % 3;
        } else {
            sceKernelUsleep(static_cast<uint32_t>(samples_us(kBlock)));  // keep the pace silently
            if (++failed % kPortRetry == 0) open_port();
        }
        // The call returned because the previous block ended: ours starts now.
        const int64_t start = now_us();
        Lock lock(*this);
        if (serial == serial_ && !paused_ && !stalled_) clock_start_us_ = start, clock_film_us_ = time;
    }
    if (port >= 0) close_port();
}

// --- The caller's thread

bool Engine::start_playing() {
    info_ = demuxer_.info();
    app::logf("engine: %s, %.1f s, %s %ux%u profile %u level %u, sound %s %u ch %u Hz, open after %lu ms",
              info_.format.c_str(), static_cast<double>(info_.duration_us) / 1e6,
              info_.codec == VideoCodec::H264 ? "H.264" : "HEVC", info_.width, info_.height, info_.profile,
              info_.level, info_.has_audio ? info_.audio_codec.c_str() : "none", info_.channels,
              info_.sample_rate, (sceKernelGetProcessTime() - opened_at_) / 1000);
    // HEVC Main 10 is fine; the H.264 kind is beyond the console's decoder.
    if (info_.codec == VideoCodec::Hevc ? info_.profile > 2 : info_.profile >= 110)
        return fail("this kind of 10-bit or 4:4:4 video is not supported by the console");
    if (info_.width > Videodec2::kMaxWidth || info_.height > Videodec2::kMaxHeight)
        return fail("pictures larger than 1920x1088 are not supported");
    if (info_.has_audio) {
        if (scePthreadCreate(&audio_thread_, nullptr, audio_main, this, "sound") < 0)
            return fail("cannot start the sound thread");
        audio_running_ = true;
    }
    audio_choice_ = info_.audio_track;
    {
        Lock lock(*this);
        want_audio_ = audio_choice_;
        subtitle_choice_ = want_subtitles_;
        has_sound_ = info_.has_audio;
    }
    for (const Track& t : info_.audio)
        app::logf("engine: sound track '%s' '%s' %s %u ch%s", t.language.c_str(), t.title.c_str(), t.codec.c_str(),
                  t.channels, t.supported ? "" : ", not supported");
    for (const Track& t : info_.subtitles)
        app::logf("engine: subtitles '%s' '%s' %s%s", t.language.c_str(), t.title.c_str(), t.codec.c_str(),
                  t.supported ? "" : ", not supported");
    hdr_ = info_.hdr ? std::make_unique<HdrTables>(info_.hlg) : nullptr;
    if (hdr_) app::logf("engine: HDR picture, %s", info_.hlg ? "HLG" : "PQ");
    stats_.width = info_.width;
    stats_.height = info_.height;
    stats_.channels = info_.channels;
    stats_.sample_rate = info_.sample_rate;
    state_ = State::Playing;
    return true;
}

// Sorts a decoded picture in and moves those whose turn has come to ready_.
void Engine::take(const Frame& frame) {
    if (frame.data) {
        frames_[static_cast<size_t>(frame.buffer)] = frame;
        order_.add(frame.pts, frame.buffer);
    }
    for (int id = 0; order_.next(id, flushed_);) {
        const Frame& next = frames_[static_cast<size_t>(id)];
        // After a seek decoding starts earlier than what was asked for.
        if (static_cast<int64_t>(next.pts) - kPtsOffset < seek_target_us_ - kTimeSlackUs) decoder_.release(next);
        else ready_.push_back(next);
    }
}

// A new decoder instead of the end of the film: at once, after a second, and at last a
// little further on.
bool Engine::recover() {
    if (position_us_ > recovered_at_us_ + kRecoveredUs) recoveries_ = 0;
    if (recoveries_ >= kMaxRecoveries) return false;
    int64_t to = position_us_;
    if (recoveries_ == kMaxRecoveries - 1 && to + 2 * kRecoveredUs < static_cast<int64_t>(info_.duration_us)) to += kRecoveredUs;
    decode_from_us_ = now_us() + int64_t{recoveries_} * 1000 * 1000;
    ++recoveries_;
    ++stats_.recoveries;
    recovered_at_us_ = to;
    bad_pictures_ = 0;
    app::logf("engine: the decoder fails, new one (%d)", recoveries_);
    seek(static_cast<uint64_t>(to) / 1000);
    return true;
}

bool Engine::decode_some() {
    if (now_us() < decode_from_us_) return true;
    const int64_t until = now_us() + kDecodeSliceUs;
    while (ready_.size() < kReady && !flushed_ && now_us() < until) {
        VideoPacket packet;
        bool have = false, end;
        {
            Lock lock(*this);
            for (; announced_ < packets_.size(); ++announced_)
                order_.announce(static_cast<uint64_t>(packets_[announced_].time_us + kPtsOffset));
            end = end_;
            if (packets_.size() > FrameOrder::kLookAhead || (end && !packets_.empty())) {
                packet = std::move(packets_.front());
                packets_.pop_front();
                packet_bytes_ -= packet.data.size();
                --announced_;
                have = true;
            }
        }
        if (!have && !end) return true;  // wait for the reader
        if (!decoder_open_) {
            if (!have) {
                flushed_ = true;
                return true;
            }
            const int rc = decoder_.open(info_.codec, info_.profile, info_.level);
            if (rc < 0) return fail(std::string("Videodec2: ") + decoder_.failed_step());
            decoder_open_ = true;
        }
        Frame frame;
        const int64_t from = now_us();
        const int rc = have ? decoder_.decode(packet.data.data(), packet.data.size(),
                                              static_cast<uint64_t>(packet.time_us + kPtsOffset), frame)
                            : decoder_.flush(frame);
        stats_.decode_ms += (static_cast<double>(now_us() - from) / 1000 - stats_.decode_ms) * (stats_.decode_ms > 0 ? 0.05 : 1);
        if (rc < 0) {
            if (++bad_pictures_ > kMaxBadPictures || !have)
                return recover() || fail(std::string("Videodec2: ") + decoder_.failed_step());
            continue;
        }
        if (frame.data) bad_pictures_ = 0;
        if (!have && !frame.data) flushed_ = true;
        take(frame);
    }
    return true;
}

// The sound thread finds stalls too but must not wait for the log file.
void Engine::log_stall(int64_t now) {
    uint32_t stalls;
    bool stalled;
    int64_t video_us, sound_us;
    {
        Lock lock(*this);
        stalls = stalls_;
        stalled = stalled_;
        video_us = packets_.empty() ? 0 : packets_.back().time_us - packets_.front().time_us;
        sound_us = samples_us(sound_count_);
    }
    if (stalls != logged_stalls_) {
        logged_stalls_ = stalls;
        stalled_at_us_ = now;
        app::logf("engine: out of data at %lu ms, left: %ld ms of pictures, %ld ms of sound", position_ms(),
                  video_us / 1000, sound_us / 1000);
    }
    if (!stalled && stalled_at_us_ != 0) {
        app::logf("engine: goes on after %ld ms", (now - stalled_at_us_) / 1000);
        stalled_at_us_ = 0;
    }
}

// Stops the clock when data runs out and starts it once there is enough again.
void Engine::manage_stall(int64_t now) {
    Lock lock(*this);
    if (paused_) return;
    const bool pictures = !ready_.empty() || flushed_;
    const int64_t start = kStartUs * std::max(speed_, kNormalSpeed) / 100;
    const bool full = full_ || (has_sound_ && samples_us(sound_count_) > kPicturesEndedUs);
    if (stalled_) {
        const int64_t video_us = packets_.empty() ? 0 : packets_.back().time_us - packets_.front().time_us;
        const bool enough = end_ || full ||
                            (video_us >= start && (!has_sound_ || samples_us(sound_count_) >= start));
        // Decoding is still on its way from the key picture to the place that was asked for.
        const bool on_the_way = !pictures && !packets_.empty() && packets_.front().time_us < seek_target_us_ - kTimeSlackUs;
        if (!enough || on_the_way || !(pictures || full) || now < decode_from_us_) return;
        stalled_ = false;
    } else if (!pictures && !end_ && !full && clock_start_us_ != 0 &&
               film_now(now) > position_us_ + 100 * 1000 * speed_ / 100) {
        stalled_ = true;
        clock_start_us_ = 0;
        ++stalls_;
        return;
    }
    // Without sound, or once it has ended, time simply passes.
    if (clock_start_us_ == 0 && (!has_sound_ || (end_ && sound_count_ == 0)))
        clock_start_us_ = now, clock_film_us_ = position_us_;
}

bool Engine::show(Nv12Image& image) {
    const Frame frame = ready_.front();
    ready_.pop_front();
    if (shown_.data) decoder_.release(shown_);
    shown_ = frame;
    show_next_ = false;
    position_us_ = static_cast<int64_t>(frame.pts) - kPtsOffset;
    if (stats_.video_frames++ == 0) {
        stats_.first_frame_ms = position_ms();
        app::logf("engine: first picture %lu ms after opening, coded %ux%u pitch %u",
                  (sceKernelGetProcessTime() - opened_at_) / 1000, frame.width, frame.height, frame.pitch);
    }
    stats_.pitch = frame.pitch;
    image.pitch = static_cast<int>(frame.pitch);
    image.width = static_cast<int>(std::min(info_.width, frame.width) & ~1u);
    image.height = static_cast<int>(std::min(info_.height, frame.height) & ~1u);  // files may round it up
    image.deep = frame.deep;
    image.hdr = hdr_.get();
    image.y = frame.data;
    image.uv = frame.data + size_t{frame.pitch} * frame.height;
    return true;
}

bool Engine::update(Nv12Image& image) {
    if (state_ == State::Opening) {
        bool opened, failed;
        {
            Lock lock(*this);
            opened = opened_;
            failed = read_failed_;
        }
        if (failed) return fail(read_error_);
        if (opened) start_playing();
        else if (sceKernelGetProcessTime() - opened_at_ > open_timeout_us_) fail("opening takes too long");
        return false;
    }
    if (state_ != State::Playing || !decode_some()) return false;

    const int64_t now = now_us();
    manage_stall(now);
    log_stall(now);
    int64_t clock;
    bool drained, waiting;
    {
        Lock lock(*this);
        // After a seek the new picture shows at once; the first one of all comes
        // with the sound, not as a frozen picture before it.
        waiting = stalled_ && serial_ == 0;
        clock = clock_start_us_ == 0 ? INT64_MIN : film_now(now + kLeadUs);
        drained = end_ && packets_.empty() && sound_count_ == 0;
    }
    const auto time_of = [](const Frame& f) { return static_cast<int64_t>(f.pts) - kPtsOffset; };
    if (!show_next_)
        while (ready_.size() > 1 && time_of(ready_[1]) <= clock) {  // the next one is due as well
            decoder_.release(ready_.front());
            ready_.pop_front();
            ++stats_.dropped_frames;
        }
    if (!ready_.empty() && (show_next_ ? !waiting : time_of(ready_.front()) <= clock)) return show(image);
    if (drained && flushed_ && ready_.empty() && clock > position_us_ + kLeadUs + 40 * 1000) {
        if (read_failed_) return fail(read_error_);
        state_ = State::Finished;
    }
    return false;
}

void Engine::set_paused(bool paused) {
    if (state_ != State::Playing) return;
    Lock lock(*this);
    paused_ = paused;
    clock_start_us_ = 0;  // the sound thread or manage_stall() starts it again
}

void Engine::seek(uint64_t ms) {
    if (state_ != State::Playing) return;
    app::logf("engine: seek to %lu ms", ms);
    drop_pictures();
    decoder_.close();  // it still holds pictures from before
    decoder_open_ = flushed_ = false;
    show_next_ = true;
    position_us_ = static_cast<int64_t>(ms) * 1000;
    Lock lock(*this);
    if (read_failed_) return;  // the reader is gone
    ++serial_;
    seek_target_us_ = position_us_;
    packets_.clear();
    packet_bytes_ = 0;
    sound_at_ = sound_count_ = silence_ = 0;
    sound_started_ = end_ = full_ = false;
    cues_.clear();
    stalled_ = true;
    stalled_at_us_ = 0;
    clock_start_us_ = 0;
}

void Engine::set_speed(int percent) {
    Lock lock(*this);
    const int64_t now = now_us();
    if (clock_start_us_ != 0) clock_film_us_ = film_now(now), clock_start_us_ = now;
    speed_ = std::clamp(percent, kSlowest, kFastest);
}

// The pictures do not notice: the sound waits, or leaves something out.
void Engine::set_sound_delay(int ms) {
    const int64_t delay = int64_t{std::clamp(ms, -kMostSoundDelay, kMostSoundDelay)} * 1000;
    Lock lock(*this);
    const int64_t more = delay - sound_delay_us_;
    sound_delay_us_ = delay;
    if (!sound_started_) return;
    auto samples = static_cast<size_t>(std::llabs(more) * kRate / 1000000);
    if (more > 0) {
        silence_ += samples;
        return;
    }
    const size_t silence = std::min(samples, silence_), sound = std::min(samples - silence, sound_count_);
    silence_ -= silence;
    sound_at_ = (sound_at_ + sound) % kSoundRoom;
    sound_count_ -= sound;
    sound_time_us_ += samples_us(sound);
}

void Engine::select_tracks(int audio, int subtitles) {
    if (state_ != State::Playing || (audio == audio_choice_ && subtitles == subtitle_choice_)) return;
    app::logf("engine: sound track %d, subtitles %d", audio, subtitles);
    audio_choice_ = audio;
    subtitle_choice_ = subtitles;
    {
        Lock lock(*this);
        want_audio_ = audio;
        want_subtitles_ = subtitles;
    }
    // What is queued belongs to the old choice: read it again from here.
    seek(position_ms());
}

std::string Engine::subtitle(bool top) const {
    if (subtitle_choice_ < 0 || !show_track_) return text_at(file_cues_, position_us_ - subtitle_delay_us_, top);
    Lock lock(*this);
    return text_at(cues_, position_us_ - subtitle_delay_us_, top);
}

bool Engine::track_cues(uint32_t& version, std::vector<Cue>& cues) const {
    Lock lock(*this);
    if (version == cue_version_) return false;
    version = cue_version_;
    cues = cues_;
    return true;
}

std::shared_ptr<const SubtitlePicture> Engine::subtitle_picture() const {
    if (subtitle_choice_ < 0 || !show_track_) return nullptr;
    Lock lock(*this);
    return picture_at(cues_, position_us_ - subtitle_delay_us_);
}

VideoPlayer::Stats Engine::stats() const {
    Stats s = stats_;
    s.audio_blocks = audio_blocks_;
    s.audio_errors = audio_errors_;
    s.warning = audio_error_;
    Lock lock(*this);
    s.stalls = stalls_;
    s.starving = stalled_ && !end_;
    s.ahead_video_ms = packets_.empty() ? 0 : static_cast<uint64_t>(std::max<int64_t>(0, packets_.back().time_us - packets_.front().time_us)) / 1000;
    s.ahead_sound_ms = static_cast<uint64_t>(samples_us(sound_count_)) / 1000;
    s.ahead_bytes = packet_bytes_;
    return s;
}

bool Engine::sync_offset(int64_t& us) const {
    Lock lock(*this);
    if (clock_start_us_ == 0 || !has_sound_) return false;
    us = film_now(now_us()) - position_us_;
    return true;
}

}  // namespace player
