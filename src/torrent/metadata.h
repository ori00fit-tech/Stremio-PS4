// What a torrent says about itself, and the "bencoded" form it is written in.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "torrent/sha1.h"

namespace torrent {

// Refers to the text it was read from.
struct Value {
    enum class Kind { None, Number, Text, List, Dictionary } kind = Kind::None;
    int64_t number = 0;
    std::string_view text;
    std::vector<Value> list;
    std::vector<std::pair<std::string_view, Value>> dictionary;

    const Value& operator[](std::string_view key) const;  // None when it is missing
    int64_t number_or(int64_t other) const { return kind == Kind::Number ? number : other; }
};
// Reads one value from the beginning. Returns the bytes it takes, 0 when it is broken.
size_t parse(std::string_view text, Value& out);

struct Info {
    struct File {
        std::string path;
        uint64_t offset = 0, length = 0;
    };
    std::string name;
    uint32_t piece_length = 0;
    uint64_t size = 0;
    std::vector<Hash> hashes;
    std::vector<File> files;
};
// False: `error` says why in plain words.
bool parse_info(std::string_view text, Info& out, std::string& error);
// The file meant by `index`, or the largest film when that is no file. -1: there is none.
int choose_file(const Info& info, int index);

std::string text_of(const Hash& hash);  // 40 digits
bool parse_hash(const std::string& hex, Hash& out);  // 40 digits

}  // namespace torrent
