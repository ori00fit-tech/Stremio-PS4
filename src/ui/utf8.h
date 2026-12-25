// UTF-8 text, one character at a time.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace ui {

// Decodes one code point and advances `i`. Malformed input yields U+FFFD.
uint32_t next_codepoint(const std::string& s, size_t& i);
void append_utf8(std::string& out, uint32_t codepoint);

}  // namespace ui
