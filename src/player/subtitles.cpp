#include "player/subtitles.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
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

std::string from_windows_1256(const std::string& s) {
    static constexpr uint16_t kHigh[128] = {
        0x20AC, 0x067E, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0679, 0x2039,
        0x0152, 0x0686, 0x0698, 0x0688, 0x06AF, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
        0x06A9, 0x2122, 0x0691, 0x203A, 0x0153, 0x200C, 0x200D, 0x06BA, 0x00A0, 0x060C, 0x00A2, 0x00A3,
        0x00A4, 0x00A5, 0x00A6, 0x00A7, 0x00A8, 0x00A9, 0x06BE, 0x00AB, 0x00AC, 0x00AD, 0x00AE, 0x00AF,
        0x00B0, 0x00B1, 0x00B2, 0x00B3, 0x00B4, 0x00B5, 0x00B6, 0x00B7, 0x00B8, 0x00B9, 0x061B, 0x00BB,
        0x00BC, 0x00BD, 0x00BE, 0x061F, 0x06C1, 0x0621, 0x0622, 0x0623, 0x0624, 0x0625, 0x0626, 0x0627,
        0x0628, 0x0629, 0x062A, 0x062B, 0x062C, 0x062D, 0x062E, 0x062F, 0x0630, 0x0631, 0x0632, 0x0633,
        0x0634, 0x0635, 0x0636, 0x00D7, 0x0637, 0x0638, 0x0639, 0x063A, 0x0640, 0x0641, 0x0642, 0x0643,
        0x00E0, 0x0644, 0x00E2, 0x0645, 0x0646, 0x0647, 0x0648, 0x00E7, 0x00E8, 0x00E9, 0x00EA, 0x00EB,
        0x0649, 0x064A, 0x00EE, 0x00EF, 0x064B, 0x064C, 0x064D, 0x064E, 0x00F4, 0x064F, 0x0650, 0x00F7,
        0x0651, 0x00F9, 0x0652, 0x00FB, 0x00FC, 0x200E, 0x200F, 0x06D2};
    std::string out;
    for (const char ch : s) {
        const auto c = static_cast<uint8_t>(ch);
        ui::append_utf8(out, c >= 0x80 ? kHigh[c - 0x80] : c);
    }
    return out;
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

// Some editors of Windows save files like this, with a mark at the beginning.
bool is_utf16(const std::string& s) { return s.compare(0, 2, "\xFF\xFE") == 0 || s.compare(0, 2, "\xFE\xFF") == 0; }

std::string from_utf16(const std::string& s) {
    const size_t high = s[0] == '\xFF' ? 1 : 0;
    const auto unit = [&](size_t i) { return static_cast<uint32_t>(static_cast<uint8_t>(s[i + high]) << 8 | static_cast<uint8_t>(s[i + 1 - high])); };
    std::string out;
    for (size_t i = 2; i + 1 < s.size(); i += 2) {
        uint32_t c = unit(i);
        if (c >= 0xD800 && c < 0xDC00 && i + 3 < s.size() && unit(i + 2) >= 0xDC00 && unit(i + 2) < 0xE000) {
            c = 0x10000 + ((c - 0xD800) << 10) + (unit(i + 2) - 0xDC00);
            i += 2;
        }
        ui::append_utf8(out, c >= 0xD800 && c < 0xE000 ? 0xFFFD : c);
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

// Some files write ".text" where they mean "text." in Arabic or Hebrew: a player that
// begins every line at the left shows that in the right place, ours does not.
std::string marks_last(const std::string& line) {
    const auto is_mark = [](uint32_t c) {
        return c == '.' || c == ',' || c == '!' || c == '?' || c == ':' || c == ';' || c == 0x060C || c == 0x061B || c == 0x061F;
    };
    const auto hidden = [](uint32_t c) { return (c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069); };
    std::vector<uint32_t> text;
    for (size_t i = 0; i < line.size();) text.push_back(ui::next_codepoint(line, i));
    size_t from = 0;
    while (from < text.size() && hidden(text[from])) ++from;
    size_t end = from, dots = 0;
    for (; end < text.size() && is_mark(text[end]); ++end) dots += text[end] == '.';
    if (end == from || dots > 1) return line;  // "...text" goes on from the line before
    size_t letter = end, last = text.size();
    while (letter < text.size() && (text[letter] == ' ' || hidden(text[letter]))) ++letter;
    while (last > 0 && (text[last - 1] == ' ' || hidden(text[last - 1]))) --last;
    const auto right_to_left = [](uint32_t c) { return (c >= 0x05D0 && c <= 0x05EA) || (c >= 0x0620 && c <= 0x064A) || (c >= 0x0671 && c <= 0x06D3); };
    if (letter == text.size() || !right_to_left(text[letter]) || is_mark(text[last - 1])) return line;
    std::string out;
    for (size_t i = 0; i < from; ++i) ui::append_utf8(out, text[i]);
    for (size_t i = letter; i < last; ++i) ui::append_utf8(out, text[i]);
    for (size_t i = end; i > from; --i) ui::append_utf8(out, text[i - 1]);
    for (size_t i = last; i < text.size(); ++i) ui::append_utf8(out, text[i]);
    return out;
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
    std::string lines;
    for (size_t at = 0; at < out.size();) {
        const size_t end = std::min(out.find('\n', at), out.size());
        lines += (at ? "\n" : "") + marks_last(out.substr(at, end - at));
        at = end + 1;
    }
    return lines;
}

namespace {

// "{\an8}" and "{\pos(960,80)}" in a text, as far as they are about up or down.
bool at_top(const std::string& marked, bool usual, int height) {
    const auto number = [&](size_t at) { return std::atoi(marked.c_str() + at); };
    bool top = usual;
    if (const size_t an = marked.find("\\an"); an != std::string::npos && marked.find('{') < an) top = number(an + 3) >= 7;
    if (const size_t pos = marked.find("\\pos("); pos != std::string::npos) {
        const size_t comma = marked.find(',', pos);
        if (comma != std::string::npos) top = number(comma + 1) * 5.0 < height * 2.0;
    }
    return top;
}

// The setting "line:10%" or "line:0" of WebVTT.
bool vtt_at_top(const std::string& times) {
    const size_t at = times.find(" line:");
    if (at == std::string::npos) return false;
    char* end = nullptr;
    const double line = std::strtod(times.c_str() + at + 6, &end);
    return line >= 0 && end != times.c_str() + at + 6 && line < (*end == '%' ? 40 : 5);
}

bool is_ass(const std::string& s) { return s.find("[Events]") != std::string::npos && s.find("\nDialogue:") != std::string::npos; }

std::vector<Cue> parse_ass(const std::string& s) {
    const AssStyles styles = parse_ass_header(s.substr(0, s.find("[Events]")));
    std::vector<Cue> cues;
    for (size_t at = s.find("[Events]"); at < s.size();) {
        const size_t end = std::min(s.find_first_of("\r\n", at), s.size());
        const std::string line = s.substr(at, end - at);
        at = end + 1;
        if (line.compare(0, 9, "Dialogue:") != 0) continue;
        // Layer, start, end, style and so on; inside MKV the times are missing and a number is in front.
        const size_t layer = line.find(','), start = line.find(',', layer + 1), stop = line.find(',', start + 1);
        if (layer == std::string::npos || start == std::string::npos || stop == std::string::npos) continue;
        Cue cue;
        const char *from = line.c_str() + layer + 1, *to = line.c_str() + start + 1;
        if (!parse_time(from, cue.start_us) || !parse_time(to, cue.end_us) || cue.end_us <= cue.start_us) continue;
        read_ass("0,0," + line.substr(stop + 1), styles, cue);
        if (!cue.text.empty()) cues.push_back(std::move(cue));
    }
    return cues;
}

std::vector<std::string> fields(const std::string& line, size_t from) {
    std::vector<std::string> all;
    while (from <= line.size()) {
        const size_t end = std::min(line.find(',', from), line.size());
        const size_t first = line.find_first_not_of(' ', from), last = line.find_last_not_of(' ', end ? end - 1 : 0);
        all.push_back(first < end && last != std::string::npos ? line.substr(first, last + 1 - first) : "");
        from = end + 1;
    }
    return all;
}

}  // namespace

void read_text(const std::string& marked, Cue& cue) {
    cue.top = at_top(marked, cue.top, AssStyles{}.height);
    cue.text = plain_text(marked);
}

AssStyles parse_ass_header(const std::string& header) {
    AssStyles styles;
    size_t name = 0, alignment = 0;
    bool old = false;  // SSA counts differently
    for (size_t at = 0; at < header.size();) {
        const size_t end = std::min(header.find_first_of("\r\n", at), header.size());
        const std::string line = header.substr(at, end - at);
        at = end + 1;
        const auto is = [&](const char* start) { return line.compare(0, std::strlen(start), start) == 0; };
        if (is("[")) old = line == "[V4 Styles]";
        else if (is("PlayResY:")) styles.height = std::max(1, std::atoi(line.c_str() + 9));
        else if (is("Format:") && styles.top.empty()) {
            const auto names = fields(line, 7);
            const auto place = [&](const char* what) {
                return static_cast<size_t>(std::find(names.begin(), names.end(), what) - names.begin());
            };
            name = place("Name"), alignment = place("Alignment");
        } else if (is("Style:")) {
            const auto values = fields(line, 6);
            if (name >= values.size() || alignment >= values.size()) continue;
            const int n = std::atoi(values[alignment].c_str());
            styles.top[values[name]] = old ? n >= 5 && n <= 7 : n >= 7;
        }
    }
    return styles;
}

void read_ass(const std::string& event, const AssStyles& styles, Cue& cue) {
    cue.text.clear();
    size_t at = 0;
    std::string style;
    for (int field = 0; field < 8; ++field) {
        const size_t from = at;
        at = event.find(',', at);
        if (at == std::string::npos) return;
        if (field == 2) style = event.substr(from, at - from);
        ++at;
    }
    const auto known = styles.top.find(style);
    cue.top = at_top(event.substr(at), known != styles.top.end() && known->second, styles.height);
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
    if (text.find("\\p1") == std::string::npos) cue.text = plain_text(text);
}

bool looks_arabic(const std::string& all) {
    std::string file = is_utf16(all) ? from_utf16(all) : all;
    if (is_ass(file)) {  // the names of its styles and commands are English
        std::string texts;
        for (const Cue& cue : parse_ass(is_utf8(file) ? file : from_windows_1256(file))) texts += cue.text + '\n';
        file = std::move(texts);
    }
    size_t arabic = 0, other = 0;
    if (is_utf8(file)) {
        for (size_t i = 0; i < file.size();) {
            const uint32_t c = ui::next_codepoint(file, i);
            if (c >= 0x0620 && c <= 0x06D3) ++arabic;
            else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c >= 0xC0) ++other;
        }
    } else {
        // Western languages have a few letters above 0xC0, Arabic hardly any others.
        for (const char ch : file) {
            const auto c = static_cast<uint8_t>(ch);
            if (c >= 0xC0) ++arabic;
            else if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) ++other;
        }
    }
    return arabic > 20 && arabic > other;
}

std::vector<Cue> parse_subtitles(const std::string& file, bool arabic) {
    std::string s = is_utf16(file) ? from_utf16(file) : file.compare(0, 3, "\xEF\xBB\xBF") == 0 ? file.substr(3) : file;
    if (!is_utf8(s)) s = arabic ? from_windows_1256(s) : from_windows_1252(s);
    std::vector<Cue> cues = is_ass(s) ? parse_ass(s) : std::vector<Cue>{};
    Cue cue;
    bool inside = false;
    const auto add = [&] {
        if (inside) {
            read_text(std::string(cue.text), cue);
            if (!cue.text.empty()) cues.push_back(cue);
        }
        inside = false;
        cue = {};
    };
    for (size_t at = cues.empty() ? 0 : s.size(); at < s.size();) {
        size_t end = s.find_first_of("\r\n", at);
        if (end == std::string::npos) end = s.size();
        const std::string line = s.substr(at, end - at);
        at = end + (s.compare(end, 2, "\r\n") == 0 ? 2 : 1);
        Cue next;
        if (parse_times(line, next)) {
            // Without a blank line before it, the number of this entry is in the last text.
            add();
            cue = next;
            cue.top = vtt_at_top(line);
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

void add_cue(std::vector<Cue>& cues, Cue cue) {
    constexpr size_t kMost = 200, kMostBytes = 32 << 20;
    if (cue.ends_pictures) {
        for (Cue& c : cues)
            if (c.picture) c.end_us = std::min(c.end_us, cue.start_us);
        if (!cue.picture) return;
    }
    cues.push_back(std::move(cue));
    size_t bytes = 0, first = cues.size();
    while (first > 0 && cues.size() - first < kMost) {
        const auto& picture = cues[first - 1].picture;
        bytes += picture ? picture->bytes() : 0;
        if (bytes > kMostBytes && first < cues.size()) break;
        --first;
    }
    cues.erase(cues.begin(), cues.begin() + static_cast<std::ptrdiff_t>(first));
}

std::string text_at(const std::vector<Cue>& cues, int64_t time_us, bool top) {
    std::vector<const std::string*> shown;
    std::string text;
    for (const Cue& cue : cues) {
        if (cue.start_us > time_us) break;
        if (cue.end_us <= time_us || cue.top != top || cue.text.empty()) continue;
        // ASS files write a text several times for its shadow and edges.
        if (std::any_of(shown.begin(), shown.end(), [&](const std::string* s) { return *s == cue.text; })) continue;
        shown.push_back(&cue.text);
        text += (text.empty() ? "" : "\n") + cue.text;
    }
    return text;
}

std::shared_ptr<const SubtitlePicture> picture_at(const std::vector<Cue>& cues, int64_t time_us) {
    for (size_t i = cues.size(); i-- > 0;)
        if (cues[i].picture && cues[i].start_us <= time_us && cues[i].end_us > time_us) return cues[i].picture;
    return nullptr;
}

}  // namespace player
