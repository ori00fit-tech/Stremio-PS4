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

std::string server_of(const std::string& url) {
    const size_t scheme = url.find("://");
    if (scheme == std::string::npos) return "";
    return url.substr(0, url.find_first_of("/?#", scheme + 3));
}

namespace {
// `to` as seen from the page `from`.
std::string resolve(const std::string& from, const std::string& to) {
    const size_t colon = to.find(':');
    if (colon != std::string::npos && to.find_first_of("/?#") > colon) return to;
    if (to.compare(0, 2, "//") == 0) return from.substr(0, from.find(':') + 1) + to;
    const std::string server = server_of(from);
    if (to.compare(0, 1, "/") == 0) return server + to;
    const std::string path = from.substr(0, from.find_first_of("?#"));
    const size_t slash = path.rfind('/');
    return (slash == std::string::npos || slash < server.size() ? server + '/' : path.substr(0, slash + 1)) + to;
}
}  // namespace

std::string redirect_target(const std::string& from, const std::string& location) {
    if (location.empty()) return "";
    const std::string to = resolve(from, location), scheme = lower(to.substr(0, 8));
    if (scheme == "https://") return to;
    return scheme.compare(0, 7, "http://") == 0 && lower(from.substr(0, 7)) == "http://" ? to : "";
}

std::string absolute_playlist(const std::string& playlist, const std::string& url) {
    std::string out;
    for (size_t at = 0; at < playlist.size();) {
        const size_t end = std::min(playlist.find('\n', at), playlist.size());
        std::string line = playlist.substr(at, end - at);
        if (!line.empty() && line[0] != '#' && line[0] != '\r') {
            line = resolve(url, line);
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
