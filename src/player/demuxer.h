// Reads a container through MediaIo: compressed pictures ready for Videodec2 and
// decoded sound. Uses FFmpeg; platform independent. Used by one thread at a time.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "player/subtitles.h"
#include "player/video_player.h"

namespace player {

enum class VideoCodec { H264, Hevc };

// A sound or subtitle track to choose from.
struct Track {
    int stream = -1;         // of the container
    std::string language;    // as the file gives it, "" when it does not
    std::string title, codec;
    uint32_t channels = 0;
    bool supported = false;
    bool pictures = false;  // subtitles that are drawn, not written
};

// A part of the film, as the file names it.
struct Chapter {
    int64_t start_us = 0, end_us = 0;  // end 0: not said
    std::string title;
};

struct MediaInfo {
    uint64_t duration_us = 0;  // 0 when unknown
    VideoCodec codec = VideoCodec::H264;
    uint32_t width = 0, height = 0;  // visible size
    uint32_t profile = 0, level = 0;
    bool has_audio = false;
    uint32_t channels = 0, sample_rate = 0;  // of the original sound
    std::string format, audio_codec;
    std::vector<Track> audio, subtitles;
    int audio_track = -1;  // in `audio`, at the start
    double pixel_shape = 1;  // width of a pixel by its height: not 1 for the films of DVDs
    int64_t picture_us = 0;  // how long one lasts, 0 when unknown
    bool hdr = false;
    bool hlg = false;  // that kind of HDR, otherwise PQ
    std::vector<Chapter> chapters;  // not checked
};

// One compressed picture: Annex B, starting with an access unit delimiter.
struct VideoPacket {
    std::vector<uint8_t> data;
    int64_t time_us = 0;
    bool key = false;
};

// 48 kHz stereo.
struct AudioChunk {
    std::vector<int16_t> samples;  // interleaved
    int64_t time_us = 0;           // of the first sample
};

class Demuxer {
public:
    enum class Read { Video, Audio, Subtitle, Nothing, End, Error };

    Demuxer();
    ~Demuxer();
    void close();  // frees everything, including the open addresses

    // On failure error() explains.
    // `stop` ends waiting for more of a live list; it must stay until close().
    bool open(MediaIo& io, const std::string& address, const std::atomic<bool>* stop = nullptr);
    const MediaInfo& info() const;
    // Times start at zero, whatever the file's own clock does. Nothing: call again.
    Read read(VideoPacket& video, AudioChunk& audio, Cue& cue);
    // Continues at the last picture at or before `time_us` that needs no other.
    bool seek(int64_t time_us);
    // Changes the tracks, as numbers in MediaInfo; -1: none. Follow with seek().
    // On failure there is no sound.
    bool select(int audio, int subtitles);
    // Another sound track than info() says, which it then does. Seek after it.
    bool start_with(int audio);
    const std::string& error() const;
    uint32_t damaged_audio_packets() const;
    uint32_t damaged_pictures() const;  // left out

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Tells whether a picture starts with an access unit delimiter and returns one.
bool has_delimiter(VideoCodec codec, const uint8_t* data, size_t size);

}  // namespace player
