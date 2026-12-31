// Reads the test clips the way the engine does. Needs FFmpeg for the host, see
// CMakeLists.txt. All clips show the same pictures: 600 of them, with a beep and a
// flash every second.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

#include "player/demuxer.h"

namespace {
int g_failures = 0;
uint64_t g_read = 0;  // bytes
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
        g_read += n;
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
    check(info.pixel_shape == 1, name + ": square pixels");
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

    check(info.chapters.size() == 3, "tracks: chapters");
    if (info.chapters.size() == 3)
        check(std::llabs(info.chapters[0].start_us) < 30000 && info.chapters[1].title == "Opening" && std::llabs(info.chapters[1].start_us - 4000000) < 30000 && std::llabs(info.chapters[1].end_us - 16000000) < 30000,
              "tracks: the second chapter");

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
    check(tracks[0].pictures != tracks[1].pictures && !tracks[2].pictures, "subtitles: drawn or written");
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
// The subtitles of a DVD: scripts/make-subtitles-clip.py --dvd.
void test_vobsub(FileIo& io) {
    using Read = player::Demuxer::Read;
    player::Demuxer demuxer;
    check(demuxer.open(io, "https://test/vobsub.mkv"), "vobsub: " + demuxer.error());
    check(std::abs(demuxer.info().pixel_shape - 64.0 / 45) < 0.01, "vobsub: shape of the pixels");
    const auto& tracks = demuxer.info().subtitles;
    check(tracks.size() == 1 && tracks[0].supported && demuxer.select(-1, 0), "vobsub: track");
    std::vector<player::Cue> cues;
    int64_t first_us = INT64_MAX;
    player::VideoPacket picture;
    player::AudioChunk sound;
    player::Cue cue;
    for (Read r; (r = demuxer.read(picture, sound, cue)) != Read::End && r != Read::Error;)
        if (r == Read::Subtitle) add_cue(cues, std::move(cue));
        else if (r == Read::Video) first_us = std::min(first_us, picture.time_us);
    check(first_us == 0, "vobsub: the film starts at " + std::to_string(first_us));
    const auto at = [&](double s) { return player::picture_at(cues, static_cast<int64_t>(s * 1e6)); };
    const auto first = at(1.5), second = at(4.5);
    check(!at(0.9) && !at(3.1) && !at(5.1) && first && second, "vobsub: times");
    if (!first || first->parts.size() != 1) return;
    const auto& p = first->parts[0];
    check(first->width == 720 && first->height == 576 && first->shape_w == 16, "vobsub: screen");
    check(p.x == 100 && p.y == 480 && p.w == 501 && p.h == 60, "vobsub: place");
    const auto pixel = [&](int x, int y) { return first->colors[p.pixels[static_cast<size_t>(y * p.w + x)]]; };
    check(pixel(0, 0) >> 24 == 255 && pixel(0, 0) == pixel(500, 59) && pixel(400, 30) != pixel(20, 30) && pixel(20, 30) >> 24 < 200, "vobsub: pixels");
}
// A live list that never grows: leaving does not have to wait for it.
void test_live_stops(FileIo& io) {
    struct Live : FileIo {
        std::unique_ptr<player::ByteSource> open(const std::string& address) override {
            auto source = FileIo::open(address);
            if (source && address.find(".m3u8") != std::string::npos) {
                auto& data = static_cast<FileSource*>(source.get())->data;
                data.resize(data.find("#EXT-X-ENDLIST"));
                data.replace(data.find("DURATION:4"), 10, "DURATION:60");
                data.erase(data.find("#EXT-X-PLAYLIST"), 26);
            }
            return source;
        }
    } live;
    live.folder = io.folder;
    std::atomic<bool> stop{false};
    std::thread viewer([&] {
        std::this_thread::sleep_for(std::chrono::seconds(2));
        stop = true;
    });
    const auto began = std::chrono::steady_clock::now();
    player::Demuxer demuxer;
    player::Demuxer::Read r = player::Demuxer::Read::Nothing;
    if (demuxer.open(live, "https://test/hls/clip.m3u8", &stop)) {
        player::VideoPacket picture;
        player::AudioChunk sound;
        player::Cue cue;
        while (r != player::Demuxer::Read::End && r != player::Demuxer::Read::Error) r = demuxer.read(picture, sound, cue);
    }
    const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
    viewer.join();
    check(took > 1500 && took < 4000, "live: left after " + std::to_string(took) + " ms");
}

// Real files with bytes changed, cut off, or with a hole. All of them must come to an end
// in time, and none may upset the sanitizers. What does not open says why.
void test_broken_files(FileIo& io, uint32_t first_seed, uint32_t seeds) {
    using Read = player::Demuxer::Read;
    int opened = 0, refused = 0;
    for (uint32_t seed = first_seed; seed < first_seed + seeds; ++seed) {
        struct Broken : FileIo {
            uint32_t random = 0;
            uint32_t next(size_t below) {
                random = random * 1664525 + 1013904223;
                return static_cast<uint32_t>((random >> 7) % std::max<size_t>(1, below));
            }
            std::unique_ptr<player::ByteSource> open(const std::string& address) override {
                auto source = FileIo::open(address);
                if (!source) return nullptr;
                auto& data = static_cast<FileSource*>(source.get())->data;
                // Without its end a list counts as live, and is waited for: see test_live_stops.
                if (address.find(".m3u8") != std::string::npos) return source;
                data.resize(std::min<size_t>(data.size(), 400000));
                // The head and the tail say how to read the rest.
                const size_t part = next(3) == 0 ? data.size() : std::min<size_t>(data.size(), 3000);
                for (uint32_t n = next(12) + 1; n > 0; --n) data[next(part)] = static_cast<char>(next(256));
                if (next(4) == 0) data.resize(data.size() / 2 + next(data.size() / 2));
                if (next(4) == 0) data.erase(next(data.size() / 2), next(2000) + 1);
                return source;
            }
        } broken;
        broken.folder = io.folder;
        broken.random = seed * 2654435761u;
        constexpr const char* kNames[] = {"subtitles.mkv", "vobsub.mkv", "clip.mkv", "hls/clip.m3u8", "hevc.mkv"};
        const std::string name = kNames[seed % 5];
        player::Demuxer demuxer;
        if (!demuxer.open(broken, "https://test/" + name)) {
            ++refused;
            check(!demuxer.error().empty(), "broken: no reason, seed " + std::to_string(seed));
            continue;
        }
        ++opened;
        const int subtitles = static_cast<int>(demuxer.info().subtitles.size());
        for (int round = 0; round < 2; ++round) {
            demuxer.select(0, subtitles ? static_cast<int>(broken.next(static_cast<size_t>(subtitles))) : -1);
            if (!demuxer.seek(round * 1500000)) break;
            player::VideoPacket picture;
            player::AudioChunk sound;
            player::Cue cue;
            int left = 50000;
            for (Read r = Read::Nothing; r != Read::End && r != Read::Error && left > 0; --left) r = demuxer.read(picture, sound, cue);
            check(left > 0, "broken: " + name + " has no end, seed " + std::to_string(seed));
        }
    }
    check(opened > 0 && refused > 0, "broken: nothing was tried");
    std::printf("broken files: %d opened, %d refused\n", opened, refused);
}
}  // namespace

// Eight megabytes of a font stand before the film; nobody waits for them.
void test_font(FileIo& io) {
    player::Demuxer demuxer;
    g_read = 0;
    check(demuxer.open(io, "https://test/font.mkv"), "font: " + demuxer.error());
    check(g_read < 4 * 1024 * 1024, "font: it is read, " + std::to_string(g_read));
    const auto& info = demuxer.info();
    check(info.audio.size() == 2 && info.subtitles.size() == 2 && info.chapters.size() == 3, "font: the film");
}

int main(int argc, char** argv) {
    FileIo io;
    io.folder = argv[1];
    if (argc > 4) {  // more of them: <testdata> <build> <first seed> <how many>
        test_broken_files(io, static_cast<uint32_t>(std::atoi(argv[3])), static_cast<uint32_t>(std::atoi(argv[4])));
        return g_failures != 0;
    }
    for (const char* name : {"clip.mp4", "hls/clip.m3u8", "clip.mkv"}) test_clip(io, name);
    test_clip(io, "hevc.mkv", true);
    test_damaged_pictures(io);
    test_reading_fails(io);
    test_subtitle_kinds(io);
    test_vobsub(io);
    test_live_stops(io);
    test_broken_files(io, 1, 60);
    io.folder = argv[2];
    test_tracks(io);
    test_font(io);
    player::Demuxer missing;
    check(!missing.open(io, "https://test/none.mp4") && !missing.error().empty(), "missing file");
    io.folder = argv[1];
    player::Demuxer other;
    check(!other.open(io, "https://test/av1.mkv") && other.error().find("AV1") != std::string::npos, "a codec we do not have");
    std::puts(g_failures ? "demuxer tests FAILED" : "demuxer tests passed");
    return g_failures != 0;
}
