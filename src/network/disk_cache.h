// Keeps answers of web servers in a folder. The number of files is fixed, so the
// folder cannot grow without end: a new entry replaces what was in its place.
#pragma once

#include <cstdint>
#include <string>

namespace network {

class DiskCache {
public:
    // `folder` has to exist. Without one nothing is kept.
    DiskCache(std::string folder, uint32_t places) : folder_(std::move(folder)), places_(places) {}

    // `stored_at` is in seconds since 1970.
    bool load(const std::string& url, std::string& body, int64_t& stored_at) const;
    // `safely`: the old one stays until the new one is complete, for what cannot be fetched again.
    bool store(const std::string& url, const std::string& body, int64_t now, bool safely = false) const;

private:
    std::string path(const std::string& url) const;

    std::string folder_;
    uint32_t places_;
};

}  // namespace network
