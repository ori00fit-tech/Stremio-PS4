#include "network/disk_cache.h"

#include <cstdio>
#include <cstring>

#include "platform/files.h"

namespace network {
namespace {
constexpr char kMagic[4] = {'S', 'P', 'C', '1'};
struct Header {
    char magic[4];
    uint32_t url_size, body_size;
    uint32_t checksum;  // of the body: the console may be switched off while writing
    int64_t stored_at;
};
constexpr size_t kMaxBody = 64u << 20;

uint32_t hash(const std::string& s) {  // FNV-1a
    uint32_t h = 2166136261u;
    for (const char c : s) h = (h ^ static_cast<uint8_t>(c)) * 16777619u;
    return h;
}
}  // namespace

std::string DiskCache::path(const std::string& url) const {
    char name[16];
    std::snprintf(name, sizeof name, "/%05u", static_cast<unsigned>(hash(url) % places_));
    return folder_ + name;
}

bool DiskCache::load(const std::string& url, std::string& body, int64_t& stored_at) const {
    std::string file;
    Header h;
    if (folder_.empty() || !platform::read_file(path(url), file) || file.size() < sizeof h) return false;
    std::memcpy(&h, file.data(), sizeof h);
    if (std::memcmp(h.magic, kMagic, sizeof kMagic) != 0 || h.url_size != url.size() ||
        file.size() != sizeof h + url.size() + h.body_size || file.compare(sizeof h, url.size(), url) != 0)
        return false;
    file.erase(0, sizeof h + url.size());
    if (hash(file) != h.checksum) return false;
    body = std::move(file);
    stored_at = h.stored_at;
    return true;
}

bool DiskCache::store(const std::string& url, const std::string& body, int64_t now, bool safely) const {
    if (folder_.empty() || body.size() > kMaxBody) return false;
    Header h = {};
    std::memcpy(h.magic, kMagic, sizeof kMagic);
    h.url_size = static_cast<uint32_t>(url.size());
    h.body_size = static_cast<uint32_t>(body.size());
    h.checksum = hash(body);
    h.stored_at = now;
    const std::string file = std::string(reinterpret_cast<const char*>(&h), sizeof h) + url + body;
    return safely ? platform::replace_file(path(url), file) : platform::write_file(path(url), file);
}

}  // namespace network
