#include "player/videodec2_ps4.h"

#include <orbis/Sysmodule.h>

#include <algorithm>
#include <cstring>

#include "app/log.h"
#include "player/decoder_config.h"

namespace player {
namespace {

// Layouts as documented by shadPS4 (videodec2.h). The library checks every
// `size` field itself and refuses structures of another size.
struct ComputeMemory {
    uint64_t size, bytes;
    void* memory;
};
struct ComputeConfig {
    uint64_t size;
    uint16_t pipe, queue;
    bool check_memory_type;
    uint8_t reserved[3];
};
struct DecoderConfig {
    uint64_t size;
    uint32_t resource_type, codec, profile, level;
    int32_t max_width, max_height, max_dpb_frames;
    uint32_t pipeline_depth;
    void* queue;
    uint64_t affinity;
    int32_t priority;
    bool optimize_progressive, check_memory_type;
    uint8_t reserved[2];
    void* extra;
};
struct DecoderMemory {
    uint64_t size, cpu_bytes;
    void* cpu;
    uint64_t gpu_bytes;
    void* gpu;
    uint64_t shared_bytes;
    void* shared;
    uint64_t max_frame_bytes;
    uint32_t frame_alignment, reserved;
};
struct Input {
    uint64_t size;
    const void* data;
    uint64_t bytes, pts, dts, attached;
};
struct Buffer {
    uint64_t size;
    void* data;
    uint64_t bytes;
    bool accepted;
};
struct Output {
    uint64_t size;
    bool valid, error;
    uint8_t pictures;
    uint32_t codec, width, pitch, height;
    void* data;
    uint64_t bytes;
    uint32_t format, pitch_bytes;
};
struct PictureInfo {  // only the start is of interest; HEVC pictures have a longer one
    uint64_t size;
    bool valid;
    uint64_t pts, dts, attached;
    uint8_t rest[0x90];
};
constexpr uint64_t kAvcInfoBytes = 0x78, kHevcInfoBytes = 0xB8;
static_assert(sizeof(PictureInfo) == kHevcInfoBytes);
static_assert(sizeof(ComputeMemory) == 0x18 && sizeof(ComputeConfig) == 0x10);
static_assert(sizeof(DecoderConfig) == 0x48 && sizeof(DecoderMemory) == 0x48);
static_assert(sizeof(Input) == 0x30 && sizeof(Buffer) == 0x20 && sizeof(Output) == 0x38);

constexpr uint32_t kCodecAvc = 1, kCodecHevc = 974921;
constexpr size_t kInputBytes = 32 * 1024 * 1024;
constexpr int kWriteBackOnion = 0, kWriteCombineGarlic = 3;
constexpr int kProtCpuGpuReadWrite = 0x33;
constexpr size_t kPage = 2 * 1024 * 1024;

size_t align_up(size_t v, size_t a) { return (v + a - 1) / a * a; }

// Looked up at run time: the module has to be loaded through sysmodule first.
struct Api {
    int32_t (*query_compute)(ComputeMemory*);
    int32_t (*allocate_queue)(const ComputeConfig*, const ComputeMemory*, void**);
    int32_t (*release_queue)(void*);
    int32_t (*query_decoder)(const DecoderConfig*, DecoderMemory*);
    int32_t (*create)(const DecoderConfig*, const DecoderMemory*, void**);
    int32_t (*destroy)(void*);
    int32_t (*decode)(void*, const Input*, Buffer*, Output*);
    int32_t (*flush)(void*, Buffer*, Output*);
    int32_t (*picture_info)(const Output*, PictureInfo*, PictureInfo*);
    int32_t (*hevc_info)(const Output*, PictureInfo*, PictureInfo*);  // optional
} g_api;
bool g_loaded = false;

template <typename F>
int find(int module, const char* name, F& function) {
    void* address = nullptr;
    const int rc = sceKernelDlsym(module, name, &address);
    function = reinterpret_cast<F>(address);
    return rc < 0 ? rc : address ? 0 : -1;
}

}  // namespace

int Videodec2::fail(const char* step, int code) {
    step_ = step;
    app::logf("videodec2: %s failed 0x%08X", step, static_cast<unsigned>(code));
    return code < 0 ? code : -1;
}

int Videodec2::load() {
    if (g_loaded) return 0;
    int rc = static_cast<int>(sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_VDECCORE));
    if (rc < 0) return fail("load VdecCore", rc);
    rc = sceSysmoduleLoadModule(ORBIS_SYSMODULE_VIDEODEC2);
    if (rc < 0) return fail("load Videodec2", rc);
    // Already loaded: this only returns the handle. The full path does not work.
    const int module = static_cast<int>(
        sceKernelLoadStartModule("libSceVideodec2.sprx", 0, nullptr, 0, nullptr, nullptr));
    if (module < 0) return fail("Videodec2 handle", module);

    if ((rc = find(module, "sceVideodec2QueryComputeMemoryInfo", g_api.query_compute)) < 0 ||
        (rc = find(module, "sceVideodec2AllocateComputeQueue", g_api.allocate_queue)) < 0 ||
        (rc = find(module, "sceVideodec2ReleaseComputeQueue", g_api.release_queue)) < 0 ||
        (rc = find(module, "sceVideodec2QueryDecoderMemoryInfo", g_api.query_decoder)) < 0 ||
        (rc = find(module, "sceVideodec2CreateDecoder", g_api.create)) < 0 ||
        (rc = find(module, "sceVideodec2DeleteDecoder", g_api.destroy)) < 0 ||
        (rc = find(module, "sceVideodec2Decode", g_api.decode)) < 0 ||
        (rc = find(module, "sceVideodec2Flush", g_api.flush)) < 0 ||
        (rc = find(module, "sceVideodec2GetAvcPictureInfo", g_api.picture_info)) < 0)
        return fail("Videodec2 functions", rc);
    if (find(module, "sceVideodec2GetHevcPictureInfo", g_api.hevc_info) < 0) g_api.hevc_info = nullptr;
    g_loaded = true;
    return 0;
}

int Videodec2::allocate(size_t size, int type, Memory& memory) {
    memory = {};
    if (size == 0) return 0;
    const size_t rounded = align_up(size, kPage);
    int rc = sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), rounded, kPage, type,
                                           &memory.physical);
    if (rc < 0) return rc;
    rc = sceKernelMapDirectMemory(&memory.address, rounded, kProtCpuGpuReadWrite, 0,
                                  memory.physical, kPage);
    if (rc < 0) {
        sceKernelReleaseDirectMemory(memory.physical, rounded);
        memory = {};
        return rc;
    }
    memory.size = rounded;
    memory_bytes_ += rounded;
    return 0;
}

void Videodec2::unmap(Memory& memory) {
    if (!memory.address) return;
    sceKernelMunmap(memory.address, memory.size);
    sceKernelReleaseDirectMemory(memory.physical, memory.size);
    memory = {};
}

int Videodec2::open(VideoCodec codec, uint32_t profile, uint32_t level) {
    close();
    memory_bytes_ = 0;
    own_timestamps_ = 0;
    info_logged_ = layout_logged_ = false;
    int rc = load();
    if (rc < 0) return rc;

    codec_ = codec;
    deep_ = codec == VideoCodec::Hevc && profile == 2;
    input_at_ = 0;
    rc = allocate(kInputBytes, kWriteBackOnion, input_);
    if (rc < 0) return fail("memory for the input", rc);

    ComputeMemory compute = {};
    compute.size = sizeof compute;
    rc = g_api.query_compute(&compute);
    if (rc < 0) return fail("QueryComputeMemoryInfo", rc);
    rc = allocate(compute.bytes, kWriteBackOnion, compute_);
    if (rc < 0) return fail("memory for the compute queue", rc);
    compute.memory = compute_.address;
    ComputeConfig queue = {};
    queue.size = sizeof queue;
    queue.check_memory_type = true;
    rc = g_api.allocate_queue(&queue, &compute, &queue_);
    if (rc < 0) {
        queue_ = nullptr;
        return fail("AllocateComputeQueue", rc);
    }

    DecoderConfig config = {};
    config.size = sizeof config;
    config.resource_type = 1;
    config.codec = codec == VideoCodec::H264 ? kCodecAvc : kCodecHevc;
    config.max_width = kMaxWidth;
    config.max_height = kMaxHeight;
    config.max_dpb_frames = 16;
    config.pipeline_depth = 4;
    config.queue = queue_;
    config.affinity = 0x3F;
    config.priority = 700;
    config.optimize_progressive = true;
    DecoderMemory memory = {};
    memory.size = sizeof memory;
    for (const DecoderLimits& limits : decoder_limits(codec, profile, level)) {
        config.profile = limits.profile;
        config.level = limits.level;
        rc = g_api.query_decoder(&config, &memory);
        app::logf("videodec2: film has profile %u level %u, asked for %u and %u -> 0x%08X", profile, level,
                  limits.profile, limits.level, static_cast<unsigned>(rc));
        if (rc >= 0) break;
    }
    if (rc < 0) return fail("QueryDecoderMemoryInfo", rc);
    app::logf("videodec2: needs compute %lu KB, cpu %lu KB, gpu %lu KB, shared %lu KB, "
              "%lu KB per frame, alignment %u",
              compute.bytes >> 10, memory.cpu_bytes >> 10, memory.gpu_bytes >> 10,
              memory.shared_bytes >> 10, memory.max_frame_bytes >> 10, memory.frame_alignment);

    buffer_size_ = memory.max_frame_bytes;
    buffer_stride_ = align_up(buffer_size_, std::max<size_t>(memory.frame_alignment, 64 * 1024));
    if ((rc = allocate(memory.cpu_bytes, kWriteBackOnion, cpu_)) < 0 ||
        (rc = allocate(memory.gpu_bytes, kWriteCombineGarlic, gpu_)) < 0 ||
        (rc = allocate(memory.shared_bytes, kWriteBackOnion, shared_)) < 0 ||
        (rc = allocate(buffer_stride_ * kBuffers, kWriteBackOnion, frames_)) < 0)
        return fail("memory for the decoder", rc);
    memory.cpu = cpu_.address;
    memory.gpu = gpu_.address;
    memory.shared = shared_.address;
    rc = g_api.create(&config, &memory, &decoder_);
    if (rc < 0) {
        decoder_ = nullptr;
        return fail("CreateDecoder", rc);
    }
    app::logf("videodec2: %s decoder created, profile %u level %u, %lu MB in total",
              codec == VideoCodec::H264 ? "H.264" : "HEVC", config.profile, config.level,
              memory_bytes_ >> 20);
    return 0;
}

int Videodec2::run(const void* input, Frame& frame) {
    frame = {};
    ++calls_;
    int index = -1;
    for (int i = 0; i < kBuffers; ++i)
        if (!busy_[i] && (index < 0 || returned_[i] < returned_[index])) index = i;
    if (index < 0) return fail("no free frame buffer", 0);

    auto* base = static_cast<uint8_t*>(frames_.address);
    Buffer buffer = {};
    buffer.size = sizeof buffer;
    buffer.data = base + static_cast<size_t>(index) * buffer_stride_;
    buffer.bytes = buffer_size_;
    Output output = {};
    output.size = sizeof output;
    const int rc = input ? g_api.decode(decoder_, static_cast<const Input*>(input), &buffer, &output)
                         : g_api.flush(decoder_, &buffer, &output);
    if (rc < 0) return fail(input ? "Decode" : "Flush", rc);
    busy_[index] = buffer.accepted;
    if (!output.valid || !output.data) return 0;

    const auto* data = static_cast<const uint8_t*>(output.data);
    if (data < base || data >= base + buffer_stride_ * kBuffers)
        return fail("frame outside our buffers", 0);
    const int shown = static_cast<int>(static_cast<size_t>(data - base) / buffer_stride_);
    busy_[shown] = true;
    frame.data = data;
    frame.buffer = shown;
    frame.width = output.width;
    frame.height = output.height;
    frame.pitch = output.pitch_bytes ? output.pitch_bytes : output.pitch;
    frame.damaged = output.error;
    frame.deep = deep_;
    const size_t end = static_cast<size_t>(data - base) - static_cast<size_t>(shown) * buffer_stride_ +
                       size_t{frame.pitch} * frame.height * 3 / 2;
    if (frame.width == 0 || frame.height == 0 || frame.pitch < frame.width * (deep_ ? 2 : 1) || end > buffer_stride_) {
        app::log_hex("videodec2: output", &output, sizeof output);
        return fail("unexpected frame layout", 0);
    }

    if (!layout_logged_) {
        layout_logged_ = true;
        app::logf("videodec2: output format %u, %ux%u, pitch %u or %u bytes, %lu bytes", output.format, output.width,
                  output.height, output.pitch, output.pitch_bytes, output.bytes);
    }

    // The decoder hands the timestamp back. It is trusted only when it is one we gave.
    PictureInfo info = {};
    int info_rc = -1;
    if (codec_ == VideoCodec::H264) {
        info.size = kAvcInfoBytes;
        info_rc = g_api.picture_info(&output, &info, nullptr);
    } else if (g_api.hevc_info) {
        info.size = kHevcInfoBytes;
        info_rc = g_api.hevc_info(&output, &info, nullptr);
    }
    const auto own = info_rc >= 0 ? std::find(inputs_.begin(), inputs_.end(), info.pts) : inputs_.end();
    if (!info_logged_ && (own != inputs_.begin() || inputs_.empty())) {
        info_logged_ = true;
        app::logf("videodec2: picture info 0x%08X valid %d, timestamp %lu, expected %lu", static_cast<unsigned>(info_rc),
                  info.valid, info.pts, inputs_.empty() ? 0 : inputs_.front());
    }
    if (own != inputs_.end()) {
        frame.pts = info.pts;
        inputs_.erase(inputs_.begin(), own + 1);  // those before it gave no picture
        ++own_timestamps_;
    } else if (!inputs_.empty()) {
        frame.pts = inputs_.front();
        inputs_.pop_front();
    }
    return 0;
}

void Videodec2::release(const Frame& frame) {
    if (frame.buffer < 0) return;
    busy_[frame.buffer] = false;
    returned_[frame.buffer] = calls_;
}

int Videodec2::decode(const uint8_t* data, size_t size, uint64_t pts, Frame& frame) {
    frame = {};
    // Up to pipeline_depth inputs are in use, so none may fill the ring.
    if (size > kInputBytes / 8) return fail("compressed picture too large", 0);
    if (input_at_ + size > kInputBytes) input_at_ = 0;
    auto* to = static_cast<uint8_t*>(input_.address) + input_at_;
    std::memcpy(to, data, size);
    input_at_ += (size + 255) / 256 * 256;
    Input input = {};
    input.size = sizeof input;
    input.data = to;
    input.bytes = size;
    input.pts = input.dts = pts;
    inputs_.push_back(pts);
    return run(&input, frame);
}

int Videodec2::flush(Frame& frame) { return run(nullptr, frame); }

void Videodec2::close() {
    if (decoder_) {
        const int rc = g_api.destroy(decoder_);
        app::logf("videodec2: delete decoder -> 0x%08X", static_cast<unsigned>(rc));
        decoder_ = nullptr;
    }
    if (queue_) {
        const int rc = g_api.release_queue(queue_);
        app::logf("videodec2: release queue -> 0x%08X", static_cast<unsigned>(rc));
        queue_ = nullptr;
    }
    for (Memory* m : {&input_, &compute_, &cpu_, &gpu_, &shared_, &frames_}) unmap(*m);
    std::fill(std::begin(busy_), std::end(busy_), false);
    inputs_.clear();
}

}  // namespace player
