#include "platform/files.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

#ifdef PS4
#include <orbis/libkernel.h>
#else
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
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

uint64_t file_size(const std::string& path) {
    const int file = open_old(path.c_str());
    if (file < 0) return 0;
#ifdef PS4
    const int64_t size = sceKernelLseek(file, 0, 2 /* from the end */);
#else
    const int64_t size = ::lseek(file, 0, SEEK_END);
#endif
    shut(file);
    return size > 0 ? static_cast<uint64_t>(size) : 0;
}

namespace {
constexpr size_t kMostEntries = 5000;
bool is_name(const char* name) { return *name && std::strcmp(name, ".") != 0 && std::strcmp(name, "..") != 0; }
}  // namespace

bool list_folder(const std::string& path, std::vector<Entry>& out, int* error) {
    out.clear();
#ifdef PS4
    const int folder = sceKernelOpen(path.c_str(), 0, 0);
    if (folder < 0) {
        if (error) *error = folder;
        return false;
    }
    constexpr size_t kRoom = 64 * 1024;
    const std::unique_ptr<char[]> room(new char[kRoom]);
    int32_t n;
    while ((n = sceKernelGetdents(folder, room.get(), kRoom)) > 0 && out.size() < kMostEntries) {
        // FreeBSD 9: number (4), length of the entry (2), kind (1), length of the name (1), name.
        constexpr size_t kHead = 8;
        const auto end = static_cast<size_t>(n);
        for (size_t at = 0; at + kHead < end;) {
            uint16_t length;
            std::memcpy(&length, room.get() + at + 4, sizeof length);
            const auto kind = static_cast<uint8_t>(room[at + 6]), name_length = static_cast<uint8_t>(room[at + 7]);
            if (length < kHead || at + length > end || kHead + name_length > length) break;
            const std::string name(room.get() + at + kHead, name_length);
            uint32_t number;
            std::memcpy(&number, room.get() + at, sizeof number);
            at += length;
            if (number == 0 && kind == 0) continue;  // removed
            if (!is_name(name.c_str())) continue;
            bool is_folder = kind == 4;
            if (kind == 0) {  // the disk does not say: only folders can be listed
                const int file = sceKernelOpen((path + "/" + name).c_str(), 0, 0);
                char some[4096];
                is_folder = file >= 0 && sceKernelGetdents(file, some, sizeof some) >= 0;
                if (file >= 0) sceKernelClose(file);
            }
            if (is_folder || kind == 8 || kind == 0) out.push_back({name, is_folder});
        }
    }
    sceKernelClose(folder);
    if (n < 0 && error) *error = n;
    return n >= 0;
#else
    DIR* const folder = ::opendir(path.c_str());
    if (!folder) {
        if (error) *error = errno;
        return false;
    }
    while (const dirent* e = ::readdir(folder)) {
        struct stat s;
        if (!is_name(e->d_name) || out.size() >= kMostEntries || ::stat((path + "/" + e->d_name).c_str(), &s) != 0) continue;
        out.push_back({e->d_name, S_ISDIR(s.st_mode)});
    }
    ::closedir(folder);
    return true;
#endif
}

}  // namespace platform
