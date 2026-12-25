// Right-to-left text for a renderer that only puts one character after the other.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace ui {

// The characters of one line from left to right. Arabic letters are replaced by their
// joined forms, vowel marks and invisible control characters are left out. A shortened
// Unicode bidirectional algorithm: letters, numbers, brackets, one level of nesting.
std::vector<uint32_t> visual_order(const std::string& line);

}  // namespace ui
