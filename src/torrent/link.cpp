#include "torrent/link.h"

#include <cstdio>
#include <cstdlib>

namespace torrent {
namespace {

constexpr char kScheme[] = "torrent:";
constexpr size_t kSchemeSize = sizeof kScheme - 1;

int digit(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

std::string plain(const std::string& text) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '%' && i + 2 < text.size() && digit(text[i + 1]) >= 0 && digit(text[i + 2]) >= 0) {
            out += static_cast<char>(digit(text[i + 1]) << 4 | digit(text[i + 2]));
            i += 2;
        } else {
            out += text[i] == '+' ? ' ' : text[i];
        }
    }
    return out;
}

}  // namespace

const std::vector<std::string> kPublicTrackers{
    "udp://tracker.opentrackr.org:1337/announce", "udp://open.stealth.si:80/announce",     "udp://tracker.torrent.eu.org:451/announce",
    "udp://exodus.desync.com:6969/announce",      "udp://open.demonii.com:1337/announce", "udp://explodie.org:6969/announce",
    "http://tracker.opentrackr.org:1337/announce"};

bool is_link(const std::string& address) { return address.compare(0, kSchemeSize, kScheme) == 0; }

bool parse_link(const std::string& address, Source& out) {
    out = {};
    if (!is_link(address)) return false;
    const size_t slash = address.find('/', kSchemeSize), question = address.find('?', kSchemeSize);
    if (slash == std::string::npos || slash > question || !parse_hash(address.substr(kSchemeSize, slash - kSchemeSize), out.hash)) return false;
    const std::string file = address.substr(slash + 1, question == std::string::npos ? question : question - slash - 1);
    char* end = nullptr;
    const long number = std::strtol(file.c_str(), &end, 10);
    if (file.empty() || *end || number < -1 || number > 1000000) return false;
    out.file = static_cast<int>(number);
    for (size_t at = question; at != std::string::npos;) {
        const size_t next = address.find('&', at + 1);
        const std::string part = address.substr(at + 1, next == std::string::npos ? next : next - at - 1);
        // "dht:..." is a way we do not have.
        if (part.compare(0, 3, "tr=") == 0)
            if (const std::string tracker = plain(part.substr(3)); tracker.find("://") != std::string::npos) out.trackers.push_back(tracker);
        at = next;
    }
    if (out.trackers.empty()) out.trackers = kPublicTrackers;
    return true;
}

std::string status_text(const Stats& s, double film_rate) {
    char line[160];
    const auto people = [](int n) { return n == 1 ? "person" : "people"; };
    if (s.state == State::Searching || s.state == State::Idle) {
        if (s.known == 0) return "Looking for people who share it...";
        if (s.connected == 0) std::snprintf(line, sizeof line, "%d %s found, connecting...", s.known, people(s.known));
        else std::snprintf(line, sizeof line, "Connected to %d %s, asking what is in it...", s.connected, people(s.connected));
    } else if (s.connected == 0) {
        std::snprintf(line, sizeof line, "Nobody who shares it is connected now, trying again...");
    } else if (s.silent_ms > 5000) {
        // Everybody at once: that is the network. Their number would only mislead.
        std::snprintf(line, sizeof line, "Nothing has arrived for %u seconds. It goes on when the network is back.", s.silent_ms / 1000);
    } else if (s.giving == 0) {
        std::snprintf(line, sizeof line, "Connected to %d %s, nobody gives anything yet", s.connected, people(s.connected));
    } else {
        std::snprintf(line, sizeof line, "%d %s, %.1f MB a second", s.giving, s.giving == 1 ? "person shares it with you" : "people share it with you", s.bytes_a_second / 1e6);
        if (film_rate > 0) {
            char more[48];
            std::snprintf(more, sizeof more, "; the film takes %.1f", film_rate / 1e6);
            return std::string(line) + more;
        }
    }
    return line;
}

}  // namespace torrent
