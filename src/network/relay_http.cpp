#include "network/relay_http.h"

#include <algorithm>
#include <cstdio>

namespace network {
namespace {

std::string lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return s;
}

// Reads digits at `at`. False when there are none or too many.
bool number(const std::string& s, size_t& at, uint64_t& value) {
    const size_t start = at;
    value = 0;
    for (; at < s.size() && s[at] >= '0' && s[at] <= '9'; ++at)
        value = value * 10 + static_cast<uint64_t>(s[at] - '0');
    return at > start && at - start < 19;
}

const char* content_type(const std::string& path) {
    const std::string name = lower(path.substr(0, path.find('?')));
    const auto ends = [&](const char* suffix, size_t n) {
        return name.size() >= n && name.compare(name.size() - n, n, suffix) == 0;
    };
    if (ends(".m3u8", 5)) return "application/vnd.apple.mpegurl";
    if (ends(".ts", 3)) return "video/mp2t";
    if (ends(".mp4", 4)) return "video/mp4";
    return "application/octet-stream";
}

}  // namespace

bool parse_relay_request(const std::string& head, RelayRequest& request) {
    request = {};
    size_t end = head.find("\r\n");
    if (end == std::string::npos) return false;
    const std::string line = head.substr(0, end);
    size_t at = 0;
    if (line.compare(0, 4, "GET ") == 0) at = 4;
    else if (line.compare(0, 5, "HEAD ") == 0) at = 5, request.head = true;
    else return false;
    const size_t space = line.find(' ', at);
    if (space == std::string::npos || line.compare(space, 8, " HTTP/1.") != 0) return false;
    request.close = line.compare(space, 9, " HTTP/1.0") == 0;
    if (line[at] != '/') return false;
    request.path = line.substr(at + 1, space - at - 1);
    // Must stay below the address the relay was started for.
    if (request.path.empty() || request.path[0] == '/' ||
        request.path.find("..") != std::string::npos)
        return false;
    for (const char c : request.path)
        if (c <= ' ' || c == 0x7F) return false;

    while (true) {
        const size_t start = end + 2;
        end = head.find("\r\n", start);
        if (end == std::string::npos || end == start) return true;
        const std::string header = lower(head.substr(start, end - start));
        if (header.compare(0, 11, "connection:") == 0) {
            if (header.find("close") != std::string::npos) request.close = true;
        } else if (header.compare(0, 6, "range:") == 0) {
            at = header.find("bytes=");
            if (at == std::string::npos) continue;
            at += 6;
            uint64_t first = 0, last = UINT64_MAX;
            if (!number(header, at, first) || at >= header.size() || header[at] != '-') continue;
            ++at;
            if (at < header.size() && (!number(header, at, last) || at != header.size())) continue;
            if (last < first) continue;
            request.ranged = true;
            request.first = first;
            request.last = last;
        }
    }
}

std::string relay_response_head(RelayRequest& request, uint64_t total, int& status) {
    status = request.first >= total ? 416 : request.ranged ? 206 : 200;
    if (status != 416) request.last = std::min(request.last, total - 1);
    char text[512];
    const auto n = [](uint64_t v) { return static_cast<unsigned long>(v); };
    if (status == 416) {
        std::snprintf(text, sizeof text,
                      "HTTP/1.1 416 Range Not Satisfiable\r\nContent-Range: bytes */%lu\r\n"
                      "Content-Length: 0\r\n",
                      n(total));
    } else {
        std::snprintf(text, sizeof text,
                      "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %lu\r\nAccept-Ranges: bytes\r\n",
                      status == 206 ? "206 Partial Content" : "200 OK", content_type(request.path),
                      n(request.last - request.first + 1));
    }
    std::string head = text;
    if (status == 206) {
        std::snprintf(text, sizeof text, "Content-Range: bytes %lu-%lu/%lu\r\n", n(request.first),
                      n(request.last), n(total));
        head += text;
    }
    return head + (request.close ? "Connection: close\r\n\r\n" : "Connection: keep-alive\r\n\r\n");
}

}  // namespace network
