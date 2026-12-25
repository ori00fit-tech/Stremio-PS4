#include "player/local_io_ps4.h"

#include <fcntl.h>

namespace player {
namespace {

class LocalFile : public ByteSource {
public:
    LocalFile(int file, uint64_t size) : file_(file), size_(size) {}
    ~LocalFile() override { sceKernelClose(file_); }
    uint64_t size() const override { return size_; }
    int32_t read(uint64_t position, uint8_t* out, uint32_t size) override {
        uint32_t done = 0;
        while (done < size) {
            const auto n = static_cast<int64_t>(
                sceKernelPread(file_, out + done, size - done, static_cast<off_t>(position + done)));
            if (n < 0) return -1;
            if (n == 0) break;
            done += static_cast<uint32_t>(n);
        }
        return static_cast<int32_t>(done);
    }
    void cancel() override {}

private:
    int file_;
    uint64_t size_;
};

}  // namespace

std::unique_ptr<ByteSource> LocalIo::open(const std::string& path) {
    const int file = sceKernelOpen(path.c_str(), 0 /* read only */, 0);
    if (file < 0) return nullptr;
    const int64_t size = sceKernelLseek(file, 0, SEEK_END);
    if (size <= 0) {
        sceKernelClose(file);
        return nullptr;
    }
    return std::make_unique<LocalFile>(file, static_cast<uint64_t>(size));
}

}  // namespace player
