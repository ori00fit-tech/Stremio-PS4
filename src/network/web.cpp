#include "network/web.h"

#include <algorithm>
#include <cctype>

namespace network {
namespace {
std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
}  // namespace

std::string header_value(const std::string& headers, const std::string& name) {
    const std::string key = lower(name) + ":";
    for (size_t at = 0; at < headers.size();) {
        const size_t end = std::min(headers.find('\n', at), headers.size());
        if (lower(headers.substr(at, std::min(key.size(), end - at))) == key) {
            const size_t first = headers.find_first_not_of(" \t", at + key.size());
            if (first == std::string::npos || first >= end) return "";
            const size_t last = headers.find_last_not_of(" \t\r\n", end - 1);
            return last < first ? "" : headers.substr(first, last - first + 1);
        }
        at = end + 1;
    }
    return "";
}

uint32_t retry_after(const std::string& headers) {
    uint32_t seconds = 0;
    for (const char c : header_value(headers, "Retry-After")) {
        if (c < '0' || c > '9') return 0;  // a date; servers that limit requests send a number
        seconds = std::min(seconds * 10 + static_cast<uint32_t>(c - '0'), 86400u);
    }
    return seconds;
}

bool is_private(const std::string& url) {
    const std::string server = server_of(url);
    return server == "https://link.stremio.com" || server == "https://api.strem.io";
}

std::string server_of(const std::string& url) {
    const size_t scheme = url.find("://");
    if (scheme == std::string::npos) return "";
    return url.substr(0, url.find_first_of("/?#", scheme + 3));
}

namespace {
// Takes "." and ".." out of a path that starts with '/'.
std::string without_dots(const std::string& path) {
    std::string out;
    for (size_t at = 0; at < path.size();) {
        const size_t end = std::min(path.find('/', at + 1), path.size());
        const std::string part = path.substr(at, end - at);
        const bool up = part == "/..";
        if (up) out.erase(std::min(out.rfind('/'), out.size()));
        if (up || part == "/.") {
            if (end == path.size()) out += '/';
        } else {
            out += part;
        }
        at = end;
    }
    return out;
}

// `to` as seen from the page `from`: RFC 3986, section 5.2. Complete addresses stay
// as they are.
std::string resolve(const std::string& from, const std::string& to) {
    const size_t colon = to.find(':');
    if (colon != std::string::npos && to.find_first_of("/?#") > colon) return to;
    if (to.compare(0, 2, "//") == 0) return from.substr(0, from.find(':') + 1) + to;
    if (to.empty() || to[0] == '#') return from.substr(0, from.find('#')) + to;
    const std::string server = server_of(from), page = from.substr(0, from.find_first_of("?#"));
    if (to[0] == '?') return page + to;
    const size_t end = std::min(to.find_first_of("?#"), to.size());
    std::string path = to.substr(0, end);
    if (path[0] != '/') {
        const size_t slash = page.rfind('/');
        path = (slash == std::string::npos || slash < server.size() ? "/" : page.substr(server.size(), slash + 1 - server.size())) + path;
    }
    return server + without_dots(path) + to.substr(end);
}
}  // namespace

std::string redirect_target(const std::string& from, const std::string& location) {
    if (location.empty()) return "";
    const std::string to = resolve(from, location), scheme = lower(to.substr(0, 8));
    if (scheme == "https://") return to;
    return scheme.compare(0, 7, "http://") == 0 && lower(from.substr(0, 7)) == "http://" ? to : "";
}

bool looks_like_playlist(const std::string& data) {
    const size_t mark = data.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
    return data.compare(mark, 7, "#EXTM3U") == 0;
}

bool looks_like_page(const std::string& data) {
    const size_t at = data.find_first_not_of("\xEF\xBB\xBF \t\r\n");
    return at == std::string::npos || data[at] == '<' || data[at] == '{';
}

std::string absolute_playlist(const std::string& playlist, const std::string& url) {
    std::string out;
    for (size_t at = 0; at < playlist.size();) {
        const size_t end = std::min(playlist.find('\n', at), playlist.size());
        std::string line = playlist.substr(at, end - at);
        if (!line.empty() && line[0] != '#' && line[0] != '\r') {
            const bool cr = line.back() == '\r';
            if (cr) line.pop_back();
            line = resolve(url, line) + (cr ? "\r" : "");
        } else if (const size_t key = line.find("URI=\""); key != std::string::npos) {
            const size_t first = key + 5, last = line.find('"', first);
            if (last != std::string::npos) line.replace(first, last - first, resolve(url, line.substr(first, last - first)));
        }
        out += line;
        if (end < playlist.size()) out += '\n';
        at = end + 1;
    }
    return out;
}

}  // namespace network
