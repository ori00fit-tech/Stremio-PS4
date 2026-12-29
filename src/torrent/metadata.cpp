#include "torrent/metadata.h"

#include <algorithm>
#include <cctype>

namespace torrent {
namespace {

constexpr int kDeepest = 32, kMostValues = 200 * 1000;
constexpr uint64_t kLargest = uint64_t{1} << 50;

struct Reader {
    std::string_view text;
    size_t at = 0;
    int values = 0;

    bool number(char end, int64_t& out) {
        const bool negative = at < text.size() && text[at] == '-';
        if (negative) ++at;
        size_t digits = 0;
        for (out = 0; at < text.size() && text[at] >= '0' && text[at] <= '9'; ++at) {
            if (++digits > 18) return false;
            out = out * 10 + (text[at] - '0');
        }
        if (negative) out = -out;
        return digits > 0 && at < text.size() && text[at++] == end;
    }
    bool string(std::string_view& out) {
        int64_t length = 0;
        if (!number(':', length) || length < 0 || static_cast<uint64_t>(length) > text.size() - at) return false;
        out = text.substr(at, static_cast<size_t>(length));
        at += static_cast<size_t>(length);
        return true;
    }
    bool value(Value& out, int depth) {
        if (at >= text.size() || depth > kDeepest || ++values > kMostValues) return false;
        const char c = text[at];
        if (c == 'i') {
            ++at;
            out.kind = Value::Kind::Number;
            return number('e', out.number);
        }
        if (c == 'l' || c == 'd') {
            ++at;
            out.kind = c == 'l' ? Value::Kind::List : Value::Kind::Dictionary;
            while (at < text.size() && text[at] != 'e') {
                std::string_view key;
                if (c == 'd' && !string(key)) return false;
                Value one;
                if (!value(one, depth + 1)) return false;
                if (c == 'd') out.dictionary.emplace_back(key, std::move(one));
                else out.list.push_back(std::move(one));
            }
            return at < text.size() && text[at++] == 'e';
        }
        out.kind = Value::Kind::Text;
        return c >= '0' && c <= '9' && string(out.text);
    }
};

bool is_film(const std::string& path) {
    std::string end = path.substr(std::min(path.size(), path.rfind('.')));
    for (char& c : end) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    for (const char* film : {".mkv", ".mp4", ".m4v", ".mov", ".avi", ".ts", ".m2ts", ".webm", ".wmv", ".mpg", ".mpeg", ".flv"})
        if (end == film) return true;
    return false;
}

}  // namespace

const Value& Value::operator[](std::string_view key) const {
    static const Value none;
    for (const auto& [name, value] : dictionary)
        if (name == key) return value;
    return none;
}

size_t parse(std::string_view text, Value& out) {
    out = {};
    Reader reader{text};
    return reader.value(out, 0) ? reader.at : 0;
}

bool parse_info(std::string_view text, Info& out, std::string& error) {
    out = {};
    Value v;
    error = "The description of the torrent is broken";
    if (parse(text, v) == 0 || v.kind != Value::Kind::Dictionary) return false;
    const Value& pieces = v["pieces"];
    if (pieces.kind != Value::Kind::Text) {
        error = "This is a torrent of the new kind (v2), which cannot be played";
        return false;
    }
    const int64_t length = v["piece length"].number_or(0);
    if (length < 16 * 1024 || length > 64 * 1024 * 1024) return false;
    out.piece_length = static_cast<uint32_t>(length);
    out.name = v["name"].text;
    const auto add = [&](std::string path, int64_t size) {
        if (size < 0 || static_cast<uint64_t>(size) > kLargest - out.size) return false;
        out.files.push_back({std::move(path), out.size, static_cast<uint64_t>(size)});
        out.size += static_cast<uint64_t>(size);
        return true;
    };
    if (v["files"].kind == Value::Kind::List) {
        for (const Value& f : v["files"].list) {
            std::string path;
            for (const Value& part : f["path"].list) path += (path.empty() ? "" : "/") + std::string(part.text);
            if (!add(std::move(path), f["length"].number_or(-1))) return false;
        }
    } else if (!add(out.name, v["length"].number_or(-1))) {
        return false;
    }
    const uint64_t count = (out.size + out.piece_length - 1) / out.piece_length;
    if (out.size == 0 || pieces.text.size() % 20 != 0 || pieces.text.size() / 20 != count) return false;
    out.hashes.resize(static_cast<size_t>(count));
    for (size_t i = 0; i < out.hashes.size(); ++i) std::copy_n(pieces.text.data() + i * 20, 20, reinterpret_cast<char*>(out.hashes[i].data()));
    error.clear();
    return true;
}

int choose_file(const Info& info, int index) {
    if (index >= 0 && static_cast<size_t>(index) < info.files.size() && info.files[static_cast<size_t>(index)].length > 0) return index;
    int best = -1;
    for (size_t i = 0; i < info.files.size(); ++i)
        if (is_film(info.files[i].path) && info.files[i].length > 0 &&
            (best < 0 || info.files[i].length > info.files[static_cast<size_t>(best)].length))
            best = static_cast<int>(i);
    return best;
}

std::string text_of(const Hash& hash) {
    std::string out;
    for (const uint8_t b : hash) out += "0123456789abcdef"[b >> 4], out += "0123456789abcdef"[b & 15];
    return out;
}

bool parse_hash(const std::string& hex, Hash& out) {
    if (hex.size() != 40) return false;
    for (size_t i = 0; i < 40; ++i) {
        const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(hex[i])));
        if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
        const int n = c <= '9' ? c - '0' : c - 'a' + 10;
        out[i / 2] = static_cast<uint8_t>(i % 2 ? out[i / 2] | n : n << 4);
    }
    return true;
}

}  // namespace torrent
