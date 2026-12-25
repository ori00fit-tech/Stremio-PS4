#include "player/subtitles.h"

#include <algorithm>
#include <cctype>
#include <cstring>

#include "ui/utf8.h"

namespace player {
namespace {

bool is_utf8(const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        const auto lead = static_cast<uint8_t>(s[i++]);
        int more = lead < 0x80 ? 0 : lead >= 0xC2 && lead < 0xE0 ? 1 : (lead & 0xF0) == 0xE0 ? 2
                 : lead >= 0xF0 && lead < 0xF5 ? 3 : -1;
        if (more < 0) return false;
        for (; more > 0; --more)
            if (i >= s.size() || (static_cast<uint8_t>(s[i++]) & 0xC0) != 0x80) return false;
    }
    return true;
}

std::string from_windows_1252(const std::string& s) {
    static constexpr uint16_t kHigh[32] = {
        0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160,
        0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD, 0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022,
        0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178};
    std::string out;
    for (const char ch : s) {
        const auto c = static_cast<uint8_t>(ch);
        ui::append_utf8(out, c >= 0x80 && c < 0xA0 ? kHigh[c - 0x80] : c);
    }
    return out;
}

// "01:02:03,456", "01:02:03.456" or "02:03.456".
bool parse_time(const char*& at, int64_t& us) {
    int64_t total = 0;
    int parts = 0;
    for (;;) {
        while (*at == ' ' || *at == '\t') ++at;
        if (*at < '0' || *at > '9') return false;
        int64_t n = 0;
        for (int digits = 0; *at >= '0' && *at <= '9'; ++at) {
            if (++digits > 6) return false;
            n = n * 10 + (*at - '0');
        }
        total = total * 60 + n;
        ++parts;
        if (*at != ':') break;
        ++at;
    }
    if (parts < 2 || parts > 3) return false;
    us = total * 1000000;
    if (*at == ',' || *at == '.') {
        ++at;
        for (int64_t unit = 100000; *at >= '0' && *at <= '9'; ++at, unit /= 10) us += (*at - '0') * unit;
    }
    return true;
}

bool parse_times(const std::string& line, Cue& cue) {
    const size_t arrow = line.find("-->");
    if (arrow == std::string::npos) return false;
    const char *start = line.c_str(), *end = line.c_str() + arrow + 3;
    return parse_time(start, cue.start_us) && parse_time(end, cue.end_us) && cue.end_us > cue.start_us;
}

}  // namespace

std::string plain_text(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '\r') continue;
        if (c == '<' && i + 1 < s.size() && (std::isalpha(static_cast<uint8_t>(s[i + 1])) || s[i + 1] == '/')) {
            const size_t end = s.find('>', i);
            if (end != std::string::npos) {
                i = end;
                continue;
            }
        }
        if (c == '{' && i + 1 < s.size() && s[i + 1] == '\\') {
            const size_t end = s.find('}', i);
            if (end != std::string::npos) {
                i = end;
                continue;
            }
        }
        if (c == '&') {
            static constexpr struct { const char *name, *text; } kEntities[] = {
                {"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&nbsp;", " "}, {"&lrm;", ""}, {"&rlm;", ""}};
            const auto* e = std::find_if(std::begin(kEntities), std::end(kEntities), [&](const auto& entity) {
                return s.compare(i, std::strlen(entity.name), entity.name) == 0;
            });
            if (e != std::end(kEntities)) {
                out += e->text;
                i += std::strlen(e->name) - 1;
                continue;
            }
        }
        if (c == '\n' && (out.empty() || out.back() == '\n')) continue;
        out += c;
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) out.pop_back();
    return out;
}

std::string ass_text(const std::string& event) {
    size_t at = 0;
    for (int field = 0; field < 8; ++field) {
        at = event.find(',', at);
        if (at == std::string::npos) return "";
        ++at;
    }
    std::string text;
    for (size_t i = at; i < event.size(); ++i) {
        if (event[i] == '\\' && i + 1 < event.size() && std::strchr("Nnh", event[i + 1])) {
            // Not inside {\...}: names of commands there may start with n.
            const size_t open = event.rfind('{', i), close = event.rfind('}', i);
            if (open == std::string::npos || open < at || (close != std::string::npos && close > open)) {
                text += event[++i] == 'h' ? ' ' : '\n';
                continue;
            }
        }
        text += event[i];
    }
    // Drawings are not text.
    if (text.find("\\p1") != std::string::npos) return "";
    return plain_text(text);
}

std::vector<Cue> parse_subtitles(const std::string& file) {
    std::string s = file.compare(0, 3, "\xEF\xBB\xBF") == 0 ? file.substr(3) : file;
    if (!is_utf8(s)) s = from_windows_1252(s);
    std::vector<Cue> cues;
    Cue cue;
    bool inside = false;
    const auto add = [&] {
        if (inside) {
            cue.text = plain_text(cue.text);
            if (!cue.text.empty()) cues.push_back(cue);
        }
        inside = false;
        cue = {};
    };
    for (size_t at = 0; at < s.size();) {
        size_t end = s.find_first_of("\r\n", at);
        if (end == std::string::npos) end = s.size();
        const std::string line = s.substr(at, end - at);
        at = end + (s.compare(end, 2, "\r\n") == 0 ? 2 : 1);
        Cue next;
        if (parse_times(line, next)) {
            // Without a blank line before it, the number of this entry is in the last text.
            add();
            cue = next;
            inside = true;
        } else if (line.find_first_not_of(" \t") == std::string::npos) {
            add();
        } else if (inside) {
            cue.text += line + '\n';
        }
    }
    add();
    std::stable_sort(cues.begin(), cues.end(),
                     [](const Cue& a, const Cue& b) { return a.start_us < b.start_us; });
    return cues;
}

std::string text_at(const std::vector<Cue>& cues, int64_t time_us) {
    std::string text;
    for (const Cue& cue : cues) {
        if (cue.start_us > time_us) break;
        if (cue.end_us > time_us) text += (text.empty() ? "" : "\n") + cue.text;
    }
    return text;
}

}  // namespace player
