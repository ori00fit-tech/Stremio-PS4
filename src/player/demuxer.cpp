#include "player/demuxer.h"

#include "player/hevc_sps.h"
#include "player/inflate.h"
#include "player/vobsub.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavcodec/bsf.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <deque>

namespace player {
namespace {

constexpr int kIoBuffer = 64 * 1024;
constexpr int kOutRate = 48000;
constexpr size_t kMaxKept = 500;  // packets
constexpr int64_t kCueUs = 4 * 1000 * 1000;  // for subtitles without a duration
constexpr int64_t kPictureUs = 60 * 1000 * 1000;  // the next one ends them
constexpr AVRational kMicroseconds{1, 1000000};

// One address opened for FFmpeg.
struct Stream {
    std::unique_ptr<ByteSource> source;
    int64_t position = 0;
};

int stream_read(void* opaque, uint8_t* out, int size) {
    auto* s = static_cast<Stream*>(opaque);
    const int32_t n = s->source->read(static_cast<uint64_t>(s->position), out, static_cast<uint32_t>(size));
    if (n < 0) return AVERROR(EIO);
    if (n == 0) return AVERROR_EOF;
    s->position += n;
    return n;
}

int64_t stream_seek(void* opaque, int64_t offset, int whence) {
    auto* s = static_cast<Stream*>(opaque);
    const auto size = static_cast<int64_t>(s->source->size());
    if (whence & AVSEEK_SIZE) return size;
    switch (whence & ~AVSEEK_FORCE) {
        case SEEK_SET: break;
        case SEEK_CUR: offset += s->position; break;
        case SEEK_END: offset += size; break;
        default: return AVERROR(EINVAL);
    }
    if (offset < 0) return AVERROR(EINVAL);
    return s->position = offset;
}

AVIOContext* open_stream(MediaIo& io, const char* address) {
    auto stream = std::make_unique<Stream>();
    stream->source = io.open(address);
    if (!stream->source) return nullptr;
    auto* buffer = static_cast<uint8_t*>(av_malloc(kIoBuffer));
    AVIOContext* pb = buffer ? avio_alloc_context(buffer, kIoBuffer, 0, stream.get(), stream_read, nullptr,
                                                  stream_seek)
                             : nullptr;
    if (!pb) {
        av_free(buffer);
        return nullptr;
    }
    stream.release();
    return pb;
}

void close_stream(AVIOContext* pb) {
    if (!pb) return;
    delete static_cast<Stream*>(pb->opaque);
    av_freep(&pb->buffer);
    avio_context_free(&pb);
}

// av_strerror() is avoided: for system errors it needs musl's per-thread data,
// which the console's threads do not have.
std::string code_text(int code) {
    if (code == AVERROR_EOF) return "end of file";
    if (code == AVERROR_INVALIDDATA) return "invalid data";
    if (code == AVERROR_DECODER_NOT_FOUND) return "no decoder";
    if (code == AVERROR_DEMUXER_NOT_FOUND) return "unknown container";
    if (code == AVERROR(EIO)) return "read error";
    if (code == AVERROR_STREAM_NOT_FOUND) return "none in this file";
    return "code " + std::to_string(code);
}

}  // namespace

bool has_delimiter(VideoCodec codec, const uint8_t* d, size_t size) {
    size_t at = 0;
    while (at + 1 < size && d[at] == 0) ++at;
    if (at < 2 || at + 1 >= size || d[at] != 1) return false;
    return codec == VideoCodec::H264 ? (d[at + 1] & 0x1F) == 9 : ((d[at + 1] >> 1) & 0x3F) == 35;
}

struct Demuxer::Impl {
    MediaIo* io = nullptr;
    const std::atomic<bool>* stop = nullptr;
    AVFormatContext* format = nullptr;
    AVBSFContext* filter = nullptr;
    AVCodecContext* decoder = nullptr;
    SwrContext* resampler = nullptr;
    AVChannelLayout in_layout = {};
    int in_rate = 0, in_format = -1;
    AVPacket* packet = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    std::deque<AVPacket*> kept;  // read while opening
    int video = -1, audio = -1, subtitle = -1;
    int64_t start_us = 0;
    int64_t next_video_us = 0, next_audio_us = 0;  // for packets without a time
    int64_t frame_us = 40000;
    uint32_t damaged = 0, damaged_pictures = 0;
    uint32_t damaged_in_a_row = 0;  // pictures
    bool draining = false;
    MediaInfo info;
    std::string error;

    ~Impl() {
        drop_kept();
        swr_free(&resampler);
        av_channel_layout_uninit(&in_layout);
        avcodec_free_context(&decoder);
        av_bsf_free(&filter);
        if (format) {
            AVIOContext* pb = format->pb;
            avformat_close_input(&format);
            close_stream(pb);
        }
        av_packet_free(&packet);
        av_frame_free(&frame);
    }

    bool fail(const char* step, int code) {
        error = std::string(step) + ": " + code_text(code);
        return false;
    }

    static int on_open(AVFormatContext* s, AVIOContext** pb, const char* url, int flags, AVDictionary** options) {
        if (flags & AVIO_FLAG_WRITE) return AVERROR(EACCES);
        // Parts of a file (EXT-X-BYTERANGE) are not supported yet.
        if (options && av_dict_get(*options, "end_offset", nullptr, 0)) return AVERROR_PATCHWELCOME;
        *pb = open_stream(*static_cast<Impl*>(s->opaque)->io, url);
        return *pb ? 0 : AVERROR(EIO);
    }
    static int on_close(AVFormatContext*, AVIOContext* pb) {
        close_stream(pb);
        return 0;
    }

    bool open(MediaIo& media_io, const std::string& address);
    int find_picture_format(const AVCodecParameters* p, int& width, int& height, int& profile, int& level);
    void drop_kept();
    bool open_video();
    void list_tracks();
    void discard_others();
    bool open_audio();
    bool read_subtitle(Cue& cue);
    PgsDecoder pgs;
    VobsubDecoder vobsub;
    int64_t pgs_start_us = 0;
    AssStyles ass;
    std::vector<uint8_t> unpacked;
    Read read(VideoPacket& out, AudioChunk& pcm, Cue& cue);
    Read read_video(VideoPacket& out);
    Read bad_picture(int code);
    bool decode_audio(AudioChunk& pcm);
    bool resample(AudioChunk& pcm);
    int64_t to_us(int64_t time, const AVStream* stream) const {
        return av_rescale_q(time, stream->time_base, kMicroseconds) - start_us;
    }
};

bool Demuxer::Impl::open(MediaIo& media_io, const std::string& address) {
    io = &media_io;
    av_log_set_level(AV_LOG_QUIET);  // its log would go to stderr
    if (!packet || !frame || !(format = avformat_alloc_context())) return fail("memory", AVERROR(ENOMEM));
    format->opaque = this;
    format->io_open = on_open;
    format->io_close2 = on_close;
    format->flags |= AVFMT_FLAG_CUSTOM_IO;
    format->max_analyze_duration = 3 * AV_TIME_BASE;
    AVIOContext* pb = open_stream(media_io, address.c_str());
    if (!pb) {
        avformat_free_context(format);
        format = nullptr;
        error = "cannot open the address";
        return false;
    }
    format->pb = pb;
    format->interrupt_callback.opaque = this;
    format->interrupt_callback.callback = [](void* self) -> int {
        const auto* flag = static_cast<Impl*>(self)->stop;
        return flag && *flag;
    };
    AVDictionary* options = nullptr;
    // FFmpeg wants to see .m3u8 in the address. Here the beginning tells, and the names
    // of the parts do not matter: MediaIo opens nothing on this console.
    uint8_t start[10] = {};
    const int got = avio_read(pb, start, sizeof start);
    avio_seek(pb, 0, SEEK_SET);
    const AVInputFormat* kind = nullptr;
    if (got == sizeof start && std::memcmp(start + (start[0] == 0xEF ? 3 : 0), "#EXTM3U", 7) == 0) {
        kind = av_find_input_format("hls");
        av_dict_set(&options, "http_persistent", "0", 0);  // connections are ours
        av_dict_set(&options, "extension_picky", "0", 0);
    }
    int rc = avformat_open_input(&format, address.c_str(), kind, &options);
    av_dict_free(&options);
    if (rc < 0) {  // the context is freed, our stream is not
        close_stream(pb);
        return fail("container", rc);
    }
    // Otherwise it reads on until the first of these subtitles, for its size.
    for (unsigned i = 0; i < format->nb_streams; ++i)
        if (AVCodecParameters* p = format->streams[i]->codecpar; p->codec_id == AV_CODEC_ID_HDMV_PGS_SUBTITLE && p->width == 0)
            p->width = 1920, p->height = 1080;
    rc = avformat_find_stream_info(format, nullptr);
    if (rc < 0) return fail("stream info", rc);

    video = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (video < 0) return fail("no video", video);
    audio = av_find_best_stream(format, AVMEDIA_TYPE_AUDIO, -1, video, nullptr, 0);
    list_tracks();
    discard_others();

    start_us = format->start_time == AV_NOPTS_VALUE ? 0 : format->start_time;
    // Without sound FFmpeg takes the time of the first subtitle: MKV does not say in which
    // order the pictures are shown. The clock of MKV starts at zero.
    if (audio < 0 && std::strncmp(format->iformat->name, "matroska", 8) == 0) start_us = 0;
    info.duration_us = format->duration > 0 ? static_cast<uint64_t>(format->duration) : 0;
    info.format = format->iformat->name;
    info.chapters.clear();
    for (unsigned i = 0; i < format->nb_chapters; ++i) {
        const AVChapter& c = *format->chapters[i];
        if (c.start == AV_NOPTS_VALUE || c.time_base.num <= 0 || c.time_base.den <= 0) continue;
        const AVDictionaryEntry* const title = av_dict_get(c.metadata, "title", nullptr, 0);
        info.chapters.push_back({av_rescale_q(c.start, c.time_base, kMicroseconds) - start_us,
                                 c.end == AV_NOPTS_VALUE ? 0 : av_rescale_q(c.end, c.time_base, kMicroseconds) - start_us, title ? title->value : ""});
    }
    return open_video() && open_audio();
}

// MPEG-TS says nothing about the pictures, so look into the first ones. What is
// read on the way is kept for read().
int Demuxer::Impl::find_picture_format(const AVCodecParameters* p, int& width, int& height, int& profile,
                                       int& level) {
    AVCodecParserContext* parser = av_parser_init(p->codec_id);
    AVCodecContext* context = avcodec_alloc_context3(nullptr);
    int rc = parser && context ? avcodec_parameters_to_context(context, p) : AVERROR(ENOMEM);
    if (parser) parser->flags |= PARSER_FLAG_COMPLETE_FRAMES;
    for (bool found = false; rc >= 0 && !found;) {
        if (kept.size() >= kMaxKept) {
            rc = AVERROR_INVALIDDATA;
            break;
        }
        rc = av_read_frame(format, packet);
        if (rc < 0) break;
        if (packet->stream_index == video) {
            uint8_t* out = nullptr;
            int size = 0;
            av_parser_parse2(parser, context, &out, &size, packet->data, packet->size, packet->pts, packet->dts,
                             packet->pos);
            if (parser->width > 0 && parser->height > 0) {
                width = parser->width;
                height = parser->height;
                profile = context->profile;
                level = context->level;
                found = true;
            }
        }
        AVPacket* copy = av_packet_alloc();
        if (!copy) rc = AVERROR(ENOMEM);
        else av_packet_move_ref(copy, packet), kept.push_back(copy);
    }
    av_parser_close(parser);
    avcodec_free_context(&context);
    return rc;
}

void Demuxer::Impl::list_tracks() {
    const auto tag = [](const AVStream* s, const char* name) {
        const AVDictionaryEntry* e = av_dict_get(s->metadata, name, nullptr, 0);
        return std::string(e ? e->value : "");
    };
    int first_supported = -1;
    for (unsigned i = 0; i < format->nb_streams; ++i) {
        const AVStream* s = format->streams[i];
        const AVCodecID codec = s->codecpar->codec_id;
        const bool sound = s->codecpar->codec_type == AVMEDIA_TYPE_AUDIO;
        if (!sound && s->codecpar->codec_type != AVMEDIA_TYPE_SUBTITLE) continue;
        Track track;
        track.stream = static_cast<int>(i);
        track.language = tag(s, "language");
        if (track.language == "und") track.language.clear();
        track.title = tag(s, "title");
        track.codec = avcodec_get_name(codec);
        if (sound) {
            track.channels = static_cast<uint32_t>(s->codecpar->ch_layout.nb_channels);
            track.supported = avcodec_find_decoder(codec) != nullptr;
            const int number = static_cast<int>(info.audio.size());
            if (track.supported && first_supported < 0) first_supported = number;
            if (track.stream == audio) info.audio_track = number;
            info.audio.push_back(std::move(track));
        } else {
            track.supported = codec == AV_CODEC_ID_SUBRIP || codec == AV_CODEC_ID_TEXT || codec == AV_CODEC_ID_ASS ||
                              codec == AV_CODEC_ID_SSA || codec == AV_CODEC_ID_MOV_TEXT || codec == AV_CODEC_ID_WEBVTT ||
                              codec == AV_CODEC_ID_HDMV_PGS_SUBTITLE || codec == AV_CODEC_ID_DVD_SUBTITLE;
            track.pictures = codec == AV_CODEC_ID_HDMV_PGS_SUBTITLE || codec == AV_CODEC_ID_DVD_SUBTITLE;
            info.subtitles.push_back(std::move(track));
        }
    }
    // Any sound we can play is better than none, and pictures alone better than nothing.
    if (info.audio_track >= 0 && !info.audio[static_cast<size_t>(info.audio_track)].supported) {
        info.audio_track = first_supported;
        audio = first_supported < 0 ? -1 : info.audio[static_cast<size_t>(first_supported)].stream;
    }
}

void Demuxer::Impl::discard_others() {
    for (unsigned i = 0; i < format->nb_streams; ++i) {
        const int n = static_cast<int>(i);
        format->streams[i]->discard = n == video || n == audio || n == subtitle ? AVDISCARD_DEFAULT : AVDISCARD_ALL;
    }
}

void Demuxer::Impl::drop_kept() {
    for (AVPacket*& p : kept) av_packet_free(&p);
    kept.clear();
}

bool Demuxer::Impl::open_video() {
    const AVStream* stream = format->streams[video];
    const AVCodecParameters* p = stream->codecpar;
    const char* name;
    if (p->codec_id == AV_CODEC_ID_H264) info.codec = VideoCodec::H264, name = "h264_mp4toannexb";
    else if (p->codec_id == AV_CODEC_ID_HEVC) info.codec = VideoCodec::Hevc, name = "hevc_mp4toannexb";
    else {
        std::string codec = avcodec_get_name(p->codec_id);
        for (char& c : codec) c = c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
        error = "The video is " + codec + ", which this console cannot play. Please choose another source";
        return false;
    }
    if (const AVRational pixel = av_guess_sample_aspect_ratio(format, format->streams[video], nullptr); pixel.num > 0 && pixel.den > 0) {
        const double shape = av_q2d(pixel);
        // Next to nothing is rounding in the file; beyond the others is nonsense.
        if (std::fabs(shape - 1) > 0.02 && shape > 0.3 && shape < 4) info.pixel_shape = shape;
    }
    int width = p->width, height = p->height, profile = p->profile, level = p->level;
    // FFmpeg leaves the HEVC profile to its decoder, which we do not have. MP4 and
    // MKV carry it in a fixed place of the "hvcC" record.
    if (p->codec_id == AV_CODEC_ID_HEVC && profile <= 0 && p->extradata_size >= 23 && p->extradata[0] == 1) {
        profile = p->extradata[1] & 0x1F;
        level = p->extradata[12];
    }
    if (width <= 0 || height <= 0 || profile <= 0 || level <= 0) {
        const int rc = find_picture_format(p, width, height, profile, level);
        if (rc < 0 && (width <= 0 || height <= 0)) return fail("picture size", rc);
    }
    info.width = static_cast<uint32_t>(width);
    info.height = static_cast<uint32_t>(height);
    info.profile = profile > 0 ? static_cast<uint32_t>(profile) & 0xFF : 0;
    info.level = level > 0 ? static_cast<uint32_t>(level) : 0;
    int transfer = 0;  // comes from the file, and may be none of the names
    static_assert(sizeof transfer == sizeof p->color_trc);
    std::memcpy(&transfer, &p->color_trc, sizeof transfer);
    if (p->codec_id == AV_CODEC_ID_HEVC && (transfer == AVCOL_TRC_UNSPECIFIED || transfer == AVCOL_TRC_RESERVED0))
        transfer = hevc_transfer(p->extradata, static_cast<size_t>(p->extradata_size));
    info.hlg = transfer == AVCOL_TRC_ARIB_STD_B67;
    info.hdr = info.hlg || transfer == AVCOL_TRC_SMPTE2084;
    const AVRational rate = stream->avg_frame_rate.num > 0 ? stream->avg_frame_rate : stream->r_frame_rate;
    if (rate.num > 0 && rate.den > 0) info.picture_us = frame_us = av_rescale(1000000, rate.den, rate.num);

    int rc = av_bsf_alloc(av_bsf_get_by_name(name), &filter);
    if (rc >= 0) rc = avcodec_parameters_copy(filter->par_in, p);
    if (rc >= 0) {
        filter->time_base_in = stream->time_base;
        rc = av_bsf_init(filter);
    }
    return rc >= 0 || fail("video filter", rc);
}

bool Demuxer::Impl::open_audio() {
    avcodec_free_context(&decoder);
    swr_free(&resampler);
    info.has_audio = false;
    if (audio < 0) return true;
    const AVCodecParameters* p = format->streams[audio]->codecpar;
    info.audio_codec = avcodec_get_name(p->codec_id);
    const AVCodec* codec = avcodec_find_decoder(p->codec_id);
    if (!codec) {
        error = "sound codec not supported: " + info.audio_codec;
        return false;
    }
    if (!(decoder = avcodec_alloc_context3(codec))) return fail("memory", AVERROR(ENOMEM));
    int rc = avcodec_parameters_to_context(decoder, p);
    if (rc >= 0) {
        decoder->pkt_timebase = format->streams[audio]->time_base;
        rc = avcodec_open2(decoder, codec, nullptr);
    }
    if (rc < 0) return fail("sound decoder", rc);
    info.has_audio = true;
    info.channels = static_cast<uint32_t>(p->ch_layout.nb_channels);
    info.sample_rate = static_cast<uint32_t>(p->sample_rate);
    return true;
}

// A film goes on without a damaged picture, but not without all of them.
Demuxer::Read Demuxer::Impl::bad_picture(int code) {
    ++damaged_pictures;
    if (code != AVERROR(ENOMEM) && ++damaged_in_a_row < 500) return Read::Nothing;
    fail("pictures", code);
    return Read::Error;
}

Demuxer::Read Demuxer::Impl::read_video(VideoPacket& out) {
    const int rc = av_bsf_receive_packet(filter, packet);
    if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) return Read::Nothing;
    if (rc < 0) return bad_picture(rc);
    damaged_in_a_row = 0;
    const AVStream* stream = format->streams[video];
    const int64_t time = packet->pts != AV_NOPTS_VALUE ? packet->pts : packet->dts;
    out.time_us = time != AV_NOPTS_VALUE ? to_us(time, stream) : next_video_us;
    next_video_us = out.time_us + frame_us;
    out.key = packet->flags & AV_PKT_FLAG_KEY;
    out.data.clear();
    const auto* data = packet->data;
    const auto size = static_cast<size_t>(packet->size);
    out.data.reserve(size + 8);
    if (!has_delimiter(info.codec, data, size)) {
        static constexpr uint8_t h264[] = {0, 0, 0, 1, 0x09, 0xF0}, hevc[] = {0, 0, 0, 1, 0x46, 0x01, 0x50};
        if (info.codec == VideoCodec::H264) out.data.assign(std::begin(h264), std::end(h264));
        else out.data.assign(std::begin(hevc), std::end(hevc));
    }
    out.data.insert(out.data.end(), data, data + size);
    av_packet_unref(packet);
    return Read::Video;
}

bool Demuxer::Impl::resample(AudioChunk& pcm) {
    if (!resampler || frame->sample_rate != in_rate || frame->format != in_format ||
        av_channel_layout_compare(&frame->ch_layout, &in_layout) != 0) {
        AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
        swr_free(&resampler);
        in_rate = frame->sample_rate;
        in_format = frame->format;
        av_channel_layout_copy(&in_layout, &frame->ch_layout);
        if (swr_alloc_set_opts2(&resampler, &stereo, AV_SAMPLE_FMT_S16, kOutRate, &in_layout,
                                static_cast<AVSampleFormat>(in_format), in_rate, 0, nullptr) < 0 ||
            swr_init(resampler) < 0) {
            swr_free(&resampler);
            return false;
        }
    }
    const int room = swr_get_out_samples(resampler, frame->nb_samples);
    if (room <= 0) return room == 0;
    const size_t before = pcm.samples.size();
    pcm.samples.resize(before + static_cast<size_t>(room) * 2);
    auto* out = reinterpret_cast<uint8_t*>(&pcm.samples[before]);
    const int n = swr_convert(resampler, &out, room, const_cast<const uint8_t**>(frame->extended_data),
                              frame->nb_samples);
    pcm.samples.resize(before + static_cast<size_t>(std::max(n, 0)) * 2);
    return n >= 0;
}

// Collects the sound of everything the decoder has ready.
bool Demuxer::Impl::decode_audio(AudioChunk& pcm) {
    pcm.samples.clear();
    while (avcodec_receive_frame(decoder, frame) >= 0) {
        const int64_t time = frame->best_effort_timestamp;
        const int64_t at = time != AV_NOPTS_VALUE ? to_us(time, format->streams[audio]) : next_audio_us;
        if (pcm.samples.empty()) pcm.time_us = at;
        if (frame->sample_rate > 0) next_audio_us = at + int64_t{frame->nb_samples} * 1000000 / frame->sample_rate;
        if (!resample(pcm)) ++damaged;
        av_frame_unref(frame);
    }
    return !pcm.samples.empty();
}

// Turns packet into a cue. False when nothing changes on the screen.
bool Demuxer::Impl::read_subtitle(Cue& cue) {
    const AVStream* stream = format->streams[subtitle];
    const auto* data = reinterpret_cast<const char*>(packet->data);
    auto size = static_cast<size_t>(std::max(packet->size, 0));
    cue = {};
    // MKV files may keep subtitles compressed.
    if (size > 0 && zlib_unpack(packet->data, size, unpacked)) {
        data = reinterpret_cast<const char*>(unpacked.data());
        size = unpacked.size();
    }
    cue.start_us = packet->pts != AV_NOPTS_VALUE ? to_us(packet->pts, stream) : 0;
    const int64_t length = av_rescale_q(packet->duration, stream->time_base, kMicroseconds);
    cue.end_us = cue.start_us + (length > 0 ? length : kCueUs);
    switch (stream->codecpar->codec_id) {
        case AV_CODEC_ID_MOV_TEXT:  // the length, the text, then styles
            if (size < 2) break;
            size = std::min(size - 2, static_cast<size_t>(static_cast<uint8_t>(data[0]) << 8 | static_cast<uint8_t>(data[1])));
            cue.text = plain_text(std::string(data + 2, size));
            break;
        case AV_CODEC_ID_ASS:
        case AV_CODEC_ID_SSA: read_ass(std::string(data, size), ass, cue); break;
        case AV_CODEC_ID_HDMV_PGS_SUBTITLE:
            // The parts of one picture may come in several packets; the first has its time.
            if (size > 0 && data[0] == 0x16) pgs_start_us = cue.start_us;
            if (!pgs.decode(reinterpret_cast<const uint8_t*>(data), size, cue.picture)) return false;
            cue.start_us = pgs_start_us;
            cue.end_us = pgs_start_us + kPictureUs;
            cue.ends_pictures = true;
            return true;
        case AV_CODEC_ID_DVD_SUBTITLE: {
            int64_t from = 0, to = -1;
            if (!vobsub.decode(reinterpret_cast<const uint8_t*>(data), size, cue.picture, from, to)) return false;
            const int64_t time = cue.start_us;
            cue.start_us = time + from;
            cue.end_us = to > 0 ? time + to : cue.start_us + (length > 0 ? length : kPictureUs);
            cue.ends_pictures = true;
            return true;
        }
        default: read_text(std::string(data, size), cue); break;
    }
    return !cue.text.empty();
}

Demuxer::Read Demuxer::Impl::read(VideoPacket& out, AudioChunk& pcm, Cue& cue) {
    if (const Read r = read_video(out); r != Read::Nothing) return r;
    if (draining) return Read::End;
    int rc = 0;
    if (kept.empty()) {
        rc = av_read_frame(format, packet);
        // Reading failed or was ended in the middle of a packet: that is no damaged picture.
        if (rc >= 0 && (packet->flags & AV_PKT_FLAG_CORRUPT) && format->pb && format->pb->error < 0) {
            rc = format->pb->error;
            av_packet_unref(packet);
        }
    } else {
        av_packet_move_ref(packet, kept.front());
        av_packet_free(&kept.front());
        kept.pop_front();
    }
    if (rc == AVERROR_EOF) {
        draining = true;
        av_bsf_send_packet(filter, nullptr);
        if (decoder) {
            avcodec_send_packet(decoder, nullptr);
            if (decode_audio(pcm)) return Read::Audio;
        }
        return Read::Nothing;
    }
    if (rc < 0) {
        fail("reading", rc);
        return Read::Error;
    }
    if (packet->stream_index == video) {
        if (rc = av_bsf_send_packet(filter, packet); rc < 0) {
            av_packet_unref(packet);
            return bad_picture(rc);
        }
        return read_video(out);
    }
    if (packet->stream_index == audio && decoder) {
        if (avcodec_send_packet(decoder, packet) < 0) ++damaged;
        av_packet_unref(packet);
        return decode_audio(pcm) ? Read::Audio : Read::Nothing;
    }
    if (packet->stream_index == subtitle) {
        const bool changed = read_subtitle(cue);
        av_packet_unref(packet);
        return changed ? Read::Subtitle : Read::Nothing;
    }
    av_packet_unref(packet);
    return Read::Nothing;
}

Demuxer::Demuxer() : impl_(std::make_unique<Impl>()) {}
Demuxer::~Demuxer() = default;
void Demuxer::close() { impl_ = std::make_unique<Impl>(); }

bool Demuxer::open(MediaIo& io, const std::string& address, const std::atomic<bool>* stop) {
    impl_ = std::make_unique<Impl>();
    impl_->stop = stop;
    return impl_->open(io, address);
}
const MediaInfo& Demuxer::info() const { return impl_->info; }
const std::string& Demuxer::error() const { return impl_->error; }
uint32_t Demuxer::damaged_audio_packets() const { return impl_->damaged; }
uint32_t Demuxer::damaged_pictures() const { return impl_->damaged_pictures; }
Demuxer::Read Demuxer::read(VideoPacket& video, AudioChunk& audio, Cue& cue) {
    return impl_->read(video, audio, cue);
}

bool Demuxer::select(int audio, int subtitles) {
    Impl& d = *impl_;
    const auto stream = [](const std::vector<Track>& tracks, int n) {
        const bool good = n >= 0 && n < static_cast<int>(tracks.size()) && tracks[static_cast<size_t>(n)].supported;
        return good ? tracks[static_cast<size_t>(n)].stream : -1;
    };
    const int old = d.audio;
    d.audio = stream(d.info.audio, audio);
    d.subtitle = stream(d.info.subtitles, subtitles);
    if (d.subtitle >= 0) {
        const AVCodecParameters* p = d.format->streams[d.subtitle]->codecpar;
        const std::string header = p->extradata ? std::string(reinterpret_cast<const char*>(p->extradata), static_cast<size_t>(p->extradata_size)) : "";
        if (p->codec_id == AV_CODEC_ID_DVD_SUBTITLE) {
            const double shape = d.info.width * d.info.pixel_shape / std::max(1u, d.info.height);
            d.vobsub.open(header, p->width, p->height, shape > 1.5);
        }
        const bool styled = p->codec_id == AV_CODEC_ID_ASS || p->codec_id == AV_CODEC_ID_SSA;
        d.ass = parse_ass_header(styled ? header : "");
    }
    d.discard_others();
    if (d.audio == old || d.open_audio()) return true;
    d.audio = -1;
    avcodec_free_context(&d.decoder);
    return false;
}

bool Demuxer::start_with(int audio) {
    if (!select(audio, -1)) return false;
    impl_->info.audio_track = audio;
    return true;
}

bool Demuxer::seek(int64_t time_us) {
    Impl& d = *impl_;
    d.pgs.reset();
    const AVStream* stream = d.format->streams[d.video];
    const int64_t target = av_rescale_q(time_us + d.start_us, kMicroseconds, stream->time_base);
    const int rc = av_seek_frame(d.format, d.video, target, AVSEEK_FLAG_BACKWARD);
    if (rc < 0) return d.fail("seeking", rc);
    d.drop_kept();
    av_bsf_flush(d.filter);
    if (d.decoder) avcodec_flush_buffers(d.decoder);
    swr_free(&d.resampler);
    d.draining = false;
    d.next_video_us = d.next_audio_us = time_us;
    return true;
}

}  // namespace player
