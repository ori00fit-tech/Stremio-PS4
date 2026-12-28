// Our own player: FFmpeg reads the container and decodes the sound, Videodec2
// decodes the pictures. The sound sets the pace.
//
// Threads: the reader fills the queues, the sound thread plays, and the caller of
// update() decodes and picks the pictures. Neither thread logs or fails loudly;
// update() reports for them.
#pragma once

#include <orbis/libkernel.h>

#include <atomic>
#include <deque>
#include <string>
#include <vector>

#include "player/demuxer.h"
#include "player/frame_order.h"
#include "player/stretch.h"
#include "player/video_player.h"
#include "player/videodec2_ps4.h"

namespace player {

class Engine : public VideoPlayer {
public:
    Engine();
    ~Engine() override;

    bool open(const Source& source) override;  // needs Source::io
    void close() override;
    bool update(Nv12Image& image) override;

    State state() const override { return state_; }
    std::string error() const override { return error_; }
    bool paused() const override { return paused_; }
    void set_paused(bool paused) override;
    void seek(uint64_t ms) override;
    uint64_t position_ms() const override { return static_cast<uint64_t>(position_us_ / 1000); }
    uint64_t duration_ms() const override { return info_.duration_us / 1000; }
    Stats stats() const override;
    bool sync_offset(int64_t& us) const override;

    const MediaInfo& info() const { return info_; }

    // Numbers in info().audio and info().subtitles; -1: none. Playback goes on at the
    // same place after a moment.
    void select_tracks(int audio, int subtitles);
    int audio_track() const { return audio_choice_; }
    int subtitle_track() const { return subtitle_choice_; }
    // Subtitles from a separate file, shown while no track of the file is chosen.
    void set_subtitles(std::vector<Cue> cues) { file_cues_ = std::move(cues); }
    // False: what set_subtitles() gave is shown although a track is chosen, which is only read.
    void show_track(bool show) { show_track_ = show; }
    // The entries of the chosen track around the present place, if there are others than at
    // `version`, which is changed.
    bool track_cues(uint32_t& version, std::vector<Cue>& cues) const;
    // Reads further ahead, as far as there is room: subtitles are translated meanwhile.
    void set_far_ahead(bool far) { far_ahead_ = far; }
    // How much later than in the file they are shown.
    void set_subtitle_delay(int ms) { subtitle_delay_us_ = int64_t{ms} * 1000; }
    // How much later than in the file the sound is heard: for televisions that are slow to
    // show or to sound. Playback goes on without a break. Stays for the next film.
    static constexpr int kMostSoundDelay = 2000;  // ms
    void set_sound_delay(int ms);
    // Percent, kSlowest to kFastest. The pitch stays. The next film starts at the usual speed.
    void set_speed(int percent);
    int speed() const { return speed_; }
    // What belongs under the picture on screen now, "" for nothing.
    std::string subtitle(bool top = false) const;  // those at the top of the screen, or the others
    std::shared_ptr<const SubtitlePicture> subtitle_picture() const;

private:
    struct Lock;
    using Frame = Videodec2::Frame;

    bool fail(const std::string& what);
    bool start_playing();
    bool decode_some();
    bool recover();
    void take(const Frame& frame);
    void manage_stall(int64_t now);
    void log_stall(int64_t now);
    bool show(Nv12Image& image);
    void drop_pictures();

    static void* reader_main(void* self);
    void reader_loop();
    void queue_audio(AudioChunk& chunk, uint32_t serial);
    static void* audio_main(void* self);
    void audio_loop();

    // --- Only the caller's thread.
    State state_ = State::Closed;
    std::string error_, address_;
    MediaIo* io_ = nullptr;
    MediaInfo info_;
    Stats stats_;
    Videodec2 decoder_;
    bool decoder_open_ = false, flushed_ = false, show_next_ = true;
    int bad_pictures_ = 0, recoveries_ = 0;
    int64_t recovered_at_us_ = 0, decode_from_us_ = 0;
    uint32_t logged_stalls_ = 0;
    int64_t stalled_at_us_ = 0;  // a stall that is in the log, 0: none
    uint64_t opened_at_ = 0, open_timeout_us_ = 0;
    int audio_choice_ = -1, subtitle_choice_ = -1;
    std::function<int(const std::vector<Track>&, int)> choose_sound_;
    std::function<int(const std::vector<Track>&)> choose_subtitles_;
    std::function<int(const std::vector<Track>&)> spare_subtitles_;
    std::vector<Cue> file_cues_;
    bool show_track_ = true;
    int64_t subtitle_delay_us_ = 0;
    int64_t position_us_ = 0;
    FrameOrder order_;
    size_t announced_ = 0;       // packets of the queue known to order_
    std::vector<Frame> frames_;  // by decoder buffer
    std::deque<Frame> ready_;    // in display order
    Frame shown_;
    OrbisPthread reader_ = {}, audio_thread_ = {};
    bool reader_running_ = false, audio_running_ = false;

    // --- Shared, guarded by mutex_.
    mutable OrbisPthreadMutex mutex_ = {};
    Demuxer demuxer_;  // the reader's; info() may be read once opened_ is set
    bool opened_ = false, end_ = false, read_failed_ = false;
    std::string read_error_;
    std::deque<VideoPacket> packets_;
    size_t packet_bytes_ = 0;
    std::unique_ptr<HdrTables> hdr_;
    std::vector<int16_t> sound_;  // ring of stereo samples
    size_t sound_at_ = 0, sound_count_ = 0;
    int64_t sound_time_us_ = 0;   // of the first sample in the ring
    size_t silence_ = 0;          // samples to be heard before that one
    int64_t sound_delay_us_ = 0;
    bool sound_started_ = false;  // the time above is valid
    uint32_t serial_ = 0;         // grows with every seek; older data is dropped
    int64_t seek_target_us_ = 0;
    int want_audio_ = -1, want_subtitles_ = -1;  // for the reader, with the next serial_
    std::vector<Cue> cues_;
    uint32_t cue_version_ = 0;
    bool has_sound_ = false;  // the chosen track is being played
    bool paused_ = false, stalled_ = true, full_ = false;
    // At this process time the film was at `clock_film_us_`; 0 while stopped.
    int64_t clock_start_us_ = 0, clock_film_us_ = 0;
    int speed_ = kNormalSpeed;
    // Where the film is, while it runs.
    int64_t film_now(int64_t now) const { return clock_film_us_ + (now - clock_start_us_) * speed_ / 100; }
    uint32_t stalls_ = 0;

    std::atomic<bool> stop_{false}, far_ahead_{false};
    std::atomic<uint32_t> audio_blocks_{0}, audio_errors_{0};
    std::atomic<int32_t> audio_error_{0};
    int16_t block_[3][Stretch::kStep * 2] = {};
    Stretch stretch_;  // the sound thread's
};

}  // namespace player
