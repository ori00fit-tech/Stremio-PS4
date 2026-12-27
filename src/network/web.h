// Whole answers from web servers, for everything but the video itself.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace network {

struct Reply {
    int status = 0;      // 0: no answer, `error` says why
    std::string body;
    std::string error;
};

// Used by one thread at a time; keeps connections open between requests.
class Web {
public:
    virtual ~Web() = default;
    // Follows redirects. `body` is sent as JSON unless `method` is GET.
    virtual Reply request(const std::string& method, const std::string& url, const std::string& body,
                          size_t max_bytes) = 0;
    Reply get(const std::string& url, size_t max_bytes) { return request("GET", url, "", max_bytes); }
};

using WebFactory = std::function<std::unique_ptr<Web>()>;

// The value of a header in the raw text of an answer, "" when it is missing.
std::string header_value(const std::string& headers, const std::string& name);
// Seconds a busy server wants to be left alone, 0 when it does not say.
uint32_t retry_after(const std::string& headers);
// The address a redirect leads to, "" when it must not be followed: only https, or
// from http to http.
std::string redirect_target(const std::string& from, const std::string& location);
// Told by its beginning: many addresses of playlists do not end in .m3u8.
bool looks_like_playlist(const std::string& data);
// A page or an answer for programs, where a film was expected.
bool looks_like_page(const std::string& data);
// Makes the relative addresses in an HLS playlist from `url` complete.
std::string absolute_playlist(const std::string& playlist, const std::string& url);
// "https://host:port"
std::string server_of(const std::string& url);
// Stremio's servers for accounts. Their answers and addresses contain keys: neither is
// kept on the disk nor written to the log.
bool is_private(const std::string& url);

}  // namespace network
