// Right-to-left text for a renderer that only puts one character after the other.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ui {

// The characters of one line from left to right. Arabic letters are replaced by their
// joined forms, invisible control characters are left out. The Unicode bidirectional
// algorithm (UAX #9) for one line, with brackets; direction marks count, embeddings and
// isolates are ignored. Vowel marks follow the letter they stand on.
std::vector<uint32_t> visual_order(const std::string& line);

// A vowel mark of Arabic: drawn on the letter before it, takes no room.
bool is_over_letter(uint32_t codepoint);

}  // namespace ui
