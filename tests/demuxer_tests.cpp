// Reads the test clips the way the engine does. Needs FFmpeg for the host, see
// CMakeLists.txt. All clips show the same pictures: 600 of them, with a beep and a
// flash every second.
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>

#include "player/demuxer.h"

namespace {
int g_failures = 0;
void check(bool ok, const std::string& what) {
    if (!ok) {
        std::printf("FAIL %s\n", what.c_str());
        ++g_failures;
    }
}

struct FileSource : player::ByteSource {
    std::string data;
    uint64_t size() const override { return data.size(); }
    int32_t read(uint64_t position, uint8_t* out, uint32_t n) override {
        if (position >= data.size()) return 0;
        n = static_cast<uint32_t>(std::min<uint64_t>(n, data.size() - position));
        std::memcpy(out, data.data() + position, n);
        return static_cast<int32_t>(n);
    }
    void cancel() override {}
};

struct FileIo : player::MediaIo {
    std::string folder;
    std::unique_ptr<player::ByteSource> open(const std::string& address) override {
        const std::string host = "https://test/";
        if (address.compare(0, host.size(), host) != 0) return nullptr;
        std::ifstream file(folder + "/" + address.substr(host.size()), std::ios::binary);
        if (!file) return nullptr;
        auto source = std::make_unique<FileSource>();
        source->data.assign(std::istreambuf_iterator<char>(file), {});
        return source;
    }
    void cancel() override {}
};

void test_clip(FileIo& io, const std::string& name, bool hevc = false) {
    using Read = player::Demuxer::Read;
    player::Demuxer demuxer;
    if (!demuxer.open(io, "https://test/" + name)) {
        check(false, name + ": " + demuxer.error());
        return;
    }
    const auto& info = demuxer.info();
    check(info.codec == (hevc ? player::VideoCodec::Hevc : player::VideoCodec::H264) &&
              info.width == (hevc ? 1920 : 1280) && info.height == (hevc ? 1080 : 720), name + ": video format");
    // The console's decoder refuses zeros.
    check(info.profile == (hevc ? 1u : 100u) && info.level == (hevc ? 120u : 40u), name + ": profile and level");
    check(info.has_audio && std::llabs(int64_t(info.duration_us) - 20000000) < 100000, name + ": sound, duration");

    const auto read_all = [&](int64_t& first_us, int64_t& beep_us, size_t& samples) {
        int pictures = 0;
        first_us = INT64_MAX;
        beep_us = -1;
        samples = 0;
        player::VideoPacket packet;
        player::AudioChunk chunk;
        player::Cue cue;
        for (Read r; (r = demuxer.read(packet, chunk, cue)) != Read::End;) {
            if (r == Read::Error) {
                check(false, name + ": " + demuxer.error());
                break;
            }
            if (r == Read::Video) {
                ++pictures;
                first_us = std::min(first_us, packet.time_us);
                const uint8_t delimiter[] = {0, 0, 0, 1, static_cast<uint8_t>(hevc ? 35 << 1 : 9)};
                check(packet.data.size() > 5 && !std::memcmp(packet.data.data(), delimiter, 5), name + ": delimiter");
            } else if (r == Read::Audio) {
                for (size_t i = 0; i < chunk.samples.size() && beep_us < 0; i += 2) {
                    const int64_t at = chunk.time_us + static_cast<int64_t>(i / 2) * 1000000 / 48000;
                    if (at > 500000 && std::abs(chunk.samples[i]) > 2500) beep_us = at;
                }
                samples += chunk.samples.size() / 2;
            }
        }
        return pictures;
    };
    int64_t first, beep;
    size_t samples;
    check(read_all(first, beep, samples) == 600, name + ": 600 pictures");
    check(samples > 955000 && samples < 965000, name + ": 20 s of sound");
    // The flash is the 31st picture.
    check(std::llabs(beep - first - 1000000) < 10000, name + ": beep with the flash");
    check(demuxer.damaged_audio_packets() == 0, name + ": damaged sound");

    check(demuxer.seek(12500000), name + ": seek");
    check(read_all(first, beep, samples) == 240 && std::llabs(first - 12000000) < 50000, name + ": keyframe before 12.5 s");
}

// Two sound tracks of different pitch and two subtitle tracks, see make-tracks-clip.sh.
// The length of every hundredth picture is destroyed: only those may be missing.
void test_damaged_pictures(FileIo& io) {
    struct Damaged : FileIo {
        std::unique_ptr<player::ByteSource> open(const std::string& address) override {
            auto source = FileIo::open(address);
            auto& data = static_cast<FileSource*>(source.get())->data;
            // An access unit delimiter or parameter set never starts with these: find the
            // pictures by the lengths in front of them.
            const auto byte = [&](size_t n) { return size_t{static_cast<uint8_t>(data[n])}; };
            size_t found = 0;
            for (size_t at = 0; at + 8 < data.size();) {
                const size_t size = byte(at) << 24 | byte(at + 1) << 16 | byte(at + 2) << 8 | byte(at + 3);
                const size_t kind = byte(at + 4);
                const bool picture = size > 40 && size < 300000 && at + 4 + size < data.size() && (kind == 0x41 || kind == 0x01);
                if (!picture) {
                    ++at;
                    continue;
                }
                const size_t next = at + 4 + size;
                if (++found % 100 == 0) {
                    data[at] = 0x7F;
                    ++damaged;
                }
                at = next;
            }
            return source;
        }
        int damaged = 0;
    } broken;
    broken.folder = io.folder;
    player::Demuxer demuxer;
    check(demuxer.open(broken, "https://test/clip.mp4"), "damaged: open");
    int pictures = 0;
    player::Demuxer::Read r;
    do {
        player::VideoPacket video;
        player::AudioChunk audio;
        player::Cue cue;
        r = demuxer.read(video, audio, cue);
        pictures += r == player::Demuxer::Read::Video;
    } while (r != player::Demuxer::Read::End && r != player::Demuxer::Read::Error);
    check(r == player::Demuxer::Read::End && broken.damaged > 2, "damaged: end");
    check(demuxer.damaged_pictures() == static_cast<uint32_t>(broken.damaged) && pictures == 600 - broken.damaged,
          "damaged: " + std::to_string(pictures) + " pictures, " + std::to_string(demuxer.damaged_pictures()) + " of " +
              std::to_string(broken.damaged) + " counted");
}

// Reading ends in the middle of the film, as when the viewer leaves: an error, no damage.
void test_reading_fails(FileIo& io) {
    struct Failing : FileIo {
        struct Source : FileSource {
            uint64_t end = 0;
            int32_t read(uint64_t position, uint8_t* out, uint32_t n) override {
                return position < end && position + n > end ? -1 : position >= end && position < end * 3 / 2 ? -1 : FileSource::read(position, out, n);
            }
        };
        std::unique_ptr<player::ByteSource> open(const std::string& address) override {
            auto whole = FileIo::open(address);
            auto source = std::make_unique<Source>();
            source->data = std::move(static_cast<FileSource*>(whole.get())->data);
            source->end = source->data.size() / 5 * 2;
            return source;
        }
    } failing;
    failing.folder = io.folder;
    player::Demuxer demuxer;
    check(demuxer.open(failing, "https://test/clip.mp4"), "failing: open");
    int pictures = 0;
    player::Demuxer::Read r;
    do {
        player::VideoPacket video;
        player::AudioChunk audio;
        player::Cue cue;
        r = demuxer.read(video, audio, cue);
        pictures += r == player::Demuxer::Read::Video;
    } while (r != player::Demuxer::Read::End && r != player::Demuxer::Read::Error);
    check(r == player::Demuxer::Read::Error && pictures > 100 && demuxer.damaged_pictures() == 0,
          "failing: " + std::to_string(pictures) + " pictures, " + std::to_string(demuxer.damaged_pictures()) + " damaged");
}

void test_tracks(FileIo& io) {
    using Read = player::Demuxer::Read;
    player::Demuxer demuxer;
    check(demuxer.open(io, "https://test/tracks.mkv"), "tracks: " + demuxer.error());
    const auto& info = demuxer.info();
    check(info.codec == player::VideoCodec::Hevc && info.profile == 2 && !info.hdr, "tracks: 10 bits");
    check(info.audio.size() == 2 && info.subtitles.size() == 2 && info.audio_track == 0, "tracks: number");
    if (info.audio.size() != 2 || info.subtitles.size() != 2) return;
    check(info.audio[1].language == "fra" && info.audio[1].title == "Low beeps" && info.audio[1].channels == 2 &&
              info.audio[1].supported && info.subtitles[0].language == "eng" && info.subtitles[1].supported,
          "tracks: description");

    // Swings through zero during one beep of 0.1 s, and the subtitles.
    const auto run = [&](int audio, int subtitles, int64_t from, std::vector<player::Cue>& cues) {
        check(demuxer.select(audio, subtitles) && demuxer.seek(from), "tracks: select");
        player::VideoPacket packet;
        player::AudioChunk chunk;
        player::Cue cue;
        cues.clear();
        int swings = 0, sign = 0;
        for (Read r; (r = demuxer.read(packet, chunk, cue)) != Read::End && r != Read::Error;) {
            if (r == Read::Subtitle) cues.push_back(cue);
            if (r != Read::Audio) continue;
            for (size_t i = 0; i < chunk.samples.size(); i += 2) {
                const int64_t at = chunk.time_us + static_cast<int64_t>(i / 2) * 1000000 / 48000;
                const int now = chunk.samples[i] > 2000 ? 1 : chunk.samples[i] < -2000 ? -1 : 0;
                if (at < 12900000 || at > 13200000 || now == 0 || now == sign) continue;
                sign = now;
                ++swings;
            }
        }
        return swings;
    };
    std::vector<player::Cue> cues;
    const int high = run(0, -1, 0, cues);
    check(high > 165 && high < 190 && cues.empty(), "tracks: first sound, " + std::to_string(high));
    const int low = run(1, 1, 0, cues);
    check(low > 60 && low < 75, "tracks: second sound, " + std::to_string(low));
    check(cues.size() == 10 && std::llabs(cues[7].start_us - 14000000) < 25000 &&
              cues[7].end_us - cues[7].start_us == 1500000 &&
              cues[7].text == "Sous-titre fran\u00e7ais num\u00e9ro 7\nDeuxi\u00e8me ligne : \u00e9 \u00e0 \u00e7 \u0153",
          "tracks: second subtitles");
    check(demuxer.start_with(1) && info.audio_track == 1 && run(1, -1, 0, cues) == low, "tracks: started with the second");
    check(!demuxer.start_with(7) || !info.has_audio, "tracks: none like that");
    check(demuxer.start_with(0) && info.audio_track == 0, "tracks: started with the first");
    run(0, 0, 8900000, cues);
    check(cues.size() == 6 && cues[0].text == "English subtitle number 4", "tracks: subtitles after a jump");
    check(run(-1, -1, 0, cues) == 0 && !info.has_audio && cues.empty(), "tracks: none");
    const int again = run(0, 0, 0, cues);
    check(again == high && info.has_audio && cues.size() == 10, "tracks: back to the first");
}

// PGS and SRT kept with zlib, and ASS: scripts/make-subtitles-clip.py.
void test_subtitle_kinds(FileIo& io) {
    using Read = player::Demuxer::Read;
    player::Demuxer demuxer;
    check(demuxer.open(io, "https://test/subtitles.mkv"), "subtitles: " + demuxer.error());
    const auto& tracks = demuxer.info().subtitles;
    check(tracks.size() == 3 && tracks[0].supported && tracks[1].supported && tracks[2].supported, "subtitles: tracks");
    if (tracks.size() != 3) return;
    const auto cues_of = [&](int track, int64_t from) {
        std::vector<player::Cue> cues;
        check(demuxer.select(-1, track) && demuxer.seek(from), "subtitles: choose");
        player::VideoPacket picture;
        player::AudioChunk sound;
        player::Cue cue;
        for (Read r; (r = demuxer.read(picture, sound, cue)) != Read::End && r != Read::Error;)
            if (r == Read::Subtitle) add_cue(cues, std::move(cue));
        return cues;
    };
    for (const int64_t from : {0, 3500000}) {
        const auto cues = cues_of(0, from);
        const auto at = [&](double s) { return player::picture_at(cues, static_cast<int64_t>(s * 1e6)); };
        const auto first = at(1.5), second = at(4.5);
        check(!at(0.9) && !at(3.1) && !at(5.1) && second && second->parts.size() == 1, "subtitles: times of pictures");
        if (from) continue;
        check(first && first->width == 1920 && first->parts.size() == 2, "subtitles: picture");
        if (!first || first->parts.size() != 2) continue;
        const auto& p = first->parts[1];
        check(p.x == 100 && p.y == 60 && p.w == 301 && p.h == 80 && p.pixels.size() == 301 * 80, "subtitles: place");
        check(p.pixels[0] == 1 && p.pixels[40 * 301 + 200] == 3 && p.pixels[40 * 301 + 20] == 4, "subtitles: pixels");
    }
    const auto srt = cues_of(1, 0);
    check(text_at(srt, 1600000, true) == "Above" && text_at(srt, 1600000).compare(0, 10, "Below, and") == 0, "subtitles: zlib text");
    const auto ass = cues_of(2, 0);
    check(text_at(ass, 1500000) == "Speech" && text_at(ass, 1500000, true) == "A sign", "subtitles: styles");
    check(text_at(ass, 2500000, true) == "A sign\nPlaced", "subtitles: placed");
}
}  // namespace

int main(int, char** argv) {
    FileIo io;
    io.folder = argv[1];
    for (const char* name : {"clip.mp4", "hls/clip.m3u8", "clip.mkv"}) test_clip(io, name);
    test_clip(io, "hevc.mkv", true);
    test_damaged_pictures(io);
    test_reading_fails(io);
    test_subtitle_kinds(io);
    io.folder = argv[2];
    test_tracks(io);
    player::Demuxer missing;
    check(!missing.open(io, "https://test/none.mp4") && !missing.error().empty(), "missing file");
    std::puts(g_failures ? "demuxer tests FAILED" : "demuxer tests passed");
    return g_failures != 0;
}
