#include "platform/files.h"

#include <cstddef>
#include <cstdint>
#include <memory>

#ifdef PS4
#include <orbis/libkernel.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#endif

namespace platform {
namespace {

#ifdef PS4
// FreeBSD's numbers; musl's header has those of Linux.
int open_new(const char* path, int mode) { return sceKernelOpen(path, 0x0001 | 0x0200 | 0x0400, static_cast<uint16_t>(mode)); }
int open_old(const char* path) { return sceKernelOpen(path, 0, 0); }
int64_t get(int file, char* to, size_t size) { return static_cast<int32_t>(sceKernelRead(file, to, size)); }
int64_t put(int file, const char* from, size_t size) { return static_cast<int32_t>(sceKernelWrite(file, from, size)); }
void shut(int file) { sceKernelClose(file); }
void settle(int file) { sceKernelFsync(file); }
bool rename_file(const char* from, const char* to) { return sceKernelRename(from, to) >= 0; }
#else
int open_new(const char* path, int mode) { return ::open(path, O_WRONLY | O_CREAT | O_TRUNC, mode); }
int open_old(const char* path) { return ::open(path, O_RDONLY); }
int64_t get(int file, char* to, size_t size) { return ::read(file, to, size); }
int64_t put(int file, const char* from, size_t size) { return ::write(file, from, size); }
void shut(int file) { ::close(file); }
void settle(int file) { ::fsync(file); }
bool rename_file(const char* from, const char* to) { return std::rename(from, to) == 0; }
#endif

}  // namespace

bool read_file(const std::string& path, std::string& out) {
    out.clear();
    const int file = open_old(path.c_str());
    if (file < 0) return false;
    constexpr size_t kChunk = 64 * 1024;
    const std::unique_ptr<char[]> chunk(new char[kChunk]);
    int64_t n;
    while ((n = get(file, chunk.get(), kChunk)) > 0) out.append(chunk.get(), static_cast<size_t>(n));
    shut(file);
    return n == 0;
}

bool write_file(const std::string& path, const std::string& data, bool secret, bool lasting) {
    const int file = open_new(path.c_str(), secret ? 0600 : 0666);
    if (file < 0) return false;
    size_t done = 0;
    while (done < data.size()) {
        const int64_t n = put(file, data.data() + done, data.size() - done);
        if (n <= 0) break;
        done += static_cast<size_t>(n);
    }
    if (lasting) settle(file);
    shut(file);
    return done == data.size();
}

bool replace_file(const std::string& path, const std::string& data, bool secret) {
    const std::string fresh = path + ".new";
    if (secret) remove_file(fresh);  // an old one would keep its rights
    // On the disk before it takes the place of the old one: the power may fail.
    return write_file(fresh, data, secret, true) && rename_file(fresh.c_str(), path.c_str());
}

void remove_file(const std::string& path) {
#ifdef PS4
    sceKernelUnlink(path.c_str());
#else
    ::unlink(path.c_str());
#endif
}

bool make_folder(const std::string& path) {
#ifdef PS4
    const int rc = sceKernelMkdir(path.c_str(), 0777);
    return rc >= 0 || rc == static_cast<int>(0x80020011);  // exists
#else
    struct stat s;
    return ::mkdir(path.c_str(), 0777) == 0 || (::stat(path.c_str(), &s) == 0 && S_ISDIR(s.st_mode));
#endif
}

}  // namespace platform
