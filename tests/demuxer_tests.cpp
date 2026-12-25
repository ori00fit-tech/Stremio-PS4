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
        for (Read r; (r = demuxer.read(packet, chunk)) != Read::End;) {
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
}  // namespace

int main(int, char** argv) {
    FileIo io;
    io.folder = argv[1];
    for (const char* name : {"clip.mp4", "hls/clip.m3u8", "clip.mkv"}) test_clip(io, name);
    test_clip(io, "hevc.mkv", true);
    player::Demuxer missing;
    check(!missing.open(io, "https://test/none.mp4") && !missing.error().empty(), "missing file");
    std::puts(g_failures ? "demuxer tests FAILED" : "demuxer tests passed");
    return g_failures != 0;
}
