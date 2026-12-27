// What may stand in the log, which people send around. Platform independent.
#pragma once

#include <algorithm>
#include <cctype>
#include <string>

namespace app {

// Of every address only the server is left: the rest, and a name before the server, may
// hold keys of the user. Every line of the log goes through here.
inline std::string without_addresses(const std::string& line) {
    std::string out;
    size_t at = 0;
    for (size_t sign; (sign = line.find("://", at)) != std::string::npos;) {
        size_t server = sign + 3, end = server;
        while (end < line.size() && !std::isspace(static_cast<unsigned char>(line[end])) && line[end] != '"') ++end;
        size_t path = std::min(line.find_first_of("/?#\\", server), end);
        if (const size_t name = line.substr(server, path - server).rfind('@'); name != std::string::npos) server += name + 1;
        out.append(line, at, sign + 3 - at);
        out.append(line, server, path - server);
        if (path < end) out += "/...";
        at = end;
    }
    return out.append(line, at, std::string::npos);
}

}  // namespace app
