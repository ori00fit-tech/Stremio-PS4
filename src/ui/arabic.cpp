#include "ui/arabic.h"

#include <algorithm>
#include <iterator>

#include "ui/utf8.h"

namespace ui {
namespace {

// Letter, its isolated form, and how many forms there are: isolated, final, initial,
// middle. With two forms it does not join the next letter. From the Unicode database.
struct Forms { uint16_t letter, isolated; uint8_t count; };
constexpr Forms kForms[] = {
    {0x0621, 0xFE80, 1}, {0x0622, 0xFE81, 2}, {0x0623, 0xFE83, 2}, {0x0624, 0xFE85, 2}, {0x0625, 0xFE87, 2},
    {0x0626, 0xFE89, 4}, {0x0627, 0xFE8D, 2}, {0x0628, 0xFE8F, 4}, {0x0629, 0xFE93, 2}, {0x062A, 0xFE95, 4},
    {0x062B, 0xFE99, 4}, {0x062C, 0xFE9D, 4}, {0x062D, 0xFEA1, 4}, {0x062E, 0xFEA5, 4}, {0x062F, 0xFEA9, 2},
    {0x0630, 0xFEAB, 2}, {0x0631, 0xFEAD, 2}, {0x0632, 0xFEAF, 2}, {0x0633, 0xFEB1, 4}, {0x0634, 0xFEB5, 4},
    {0x0635, 0xFEB9, 4}, {0x0636, 0xFEBD, 4}, {0x0637, 0xFEC1, 4}, {0x0638, 0xFEC5, 4}, {0x0639, 0xFEC9, 4},
    {0x063A, 0xFECD, 4}, {0x0641, 0xFED1, 4}, {0x0642, 0xFED5, 4}, {0x0643, 0xFED9, 4}, {0x0644, 0xFEDD, 4},
    {0x0645, 0xFEE1, 4}, {0x0646, 0xFEE5, 4}, {0x0647, 0xFEE9, 4}, {0x0648, 0xFEED, 2}, {0x0649, 0xFEEF, 2},
    {0x064A, 0xFEF1, 4}, {0x0679, 0xFB66, 4}, {0x067A, 0xFB5E, 4}, {0x067B, 0xFB52, 4}, {0x067E, 0xFB56, 4},
    {0x067F, 0xFB62, 4}, {0x0680, 0xFB5A, 4}, {0x0683, 0xFB76, 4}, {0x0684, 0xFB72, 4}, {0x0686, 0xFB7A, 4},
    {0x0687, 0xFB7E, 4}, {0x0688, 0xFB88, 2}, {0x068C, 0xFB84, 2}, {0x068D, 0xFB82, 2}, {0x068E, 0xFB86, 2},
    {0x0691, 0xFB8C, 2}, {0x0698, 0xFB8A, 2}, {0x06A4, 0xFB6A, 4}, {0x06A6, 0xFB6E, 4}, {0x06A9, 0xFB8E, 4},
    {0x06AD, 0xFBD3, 4}, {0x06AF, 0xFB92, 4}, {0x06B1, 0xFB9A, 4}, {0x06B3, 0xFB96, 4}, {0x06BA, 0xFB9E, 2},
    {0x06BB, 0xFBA0, 4}, {0x06BE, 0xFBAA, 4}, {0x06C6, 0xFBD9, 2}, {0x06C7, 0xFBD7, 2}, {0x06C8, 0xFBDB, 2},
    {0x06CB, 0xFBDE, 2}, {0x06CC, 0xFBFC, 4}, {0x06D0, 0xFBE4, 4}};
constexpr uint32_t kTatweel = 0x0640, kLam = 0x0644, kJoiner = 0x200D;

const Forms* forms(uint32_t c) {
    const auto at = std::lower_bound(std::begin(kForms), std::end(kForms), c,
                                     [](const Forms& f, uint32_t letter) { return f.letter < letter; });
    return at != std::end(kForms) && at->letter == c ? at : nullptr;
}
bool joins_next(uint32_t c) {
    const Forms* f = forms(c);
    return c == kTatweel || c == kJoiner || (f && f->count == 4);
}
bool joins_previous(uint32_t c) {
    const Forms* f = forms(c);
    return c == kTatweel || c == kJoiner || (f && f->count > 1);
}

bool is_mark(uint32_t c) {
    return (c >= 0x0591 && c <= 0x05C7 && c != 0x05BE && c != 0x05C0 && c != 0x05C3 && c != 0x05C6) ||
           (c >= 0x0610 && c <= 0x061A) || (c >= 0x064B && c <= 0x065F) || c == 0x0670 ||
           (c >= 0x06D6 && c <= 0x06ED && c != 0x06DD && c != 0x06DE && c != 0x06E5 && c != 0x06E6 && c != 0x06E9);
}
bool is_control(uint32_t c) {
    return (c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2060 && c <= 0x2069) ||
           c == 0x061C || c == 0xFEFF;
}

// They are invisible, but count as a letter of their direction.
bool is_side(uint32_t c) { return c == 0x200E || c == 0x200F; }

std::vector<uint32_t> join(const std::vector<uint32_t>& in) {
    std::vector<uint32_t> out;
    for (size_t i = 0; i < in.size(); ++i) {
        const Forms* f = forms(in[i]);
        const bool before = i > 0 && joins_next(in[i - 1]) && joins_previous(in[i]);
        const uint32_t next = i + 1 < in.size() ? in[i + 1] : 0;
        if (in[i] == kLam) {  // Lam and Alef become one character
            const uint32_t both = next == 0x0622 ? 0xFEF5 : next == 0x0623 ? 0xFEF7 : next == 0x0625 ? 0xFEF9
                                : next == 0x0627 ? 0xFEFB : 0;
            if (both) {
                out.push_back(both + (before ? 1 : 0));
                ++i;
                continue;
            }
        }
        if (!f) {
            if (!is_control(in[i]) || is_side(in[i])) out.push_back(in[i]);
            continue;
        }
        const bool after = f->count == 4 && joins_previous(next);
        out.push_back(f->isolated + (before ? 1u : 0u) + (after ? 2u : 0u));
    }
    return out;
}

enum class Kind { Left, Right, Number, Neutral };
Kind kind(uint32_t c) {
    if (is_side(c)) return c == 0x200F ? Kind::Right : Kind::Left;
    if (c == 0x060C) return Kind::Neutral;  // the Arabic comma
    if ((c >= '0' && c <= '9') || (c >= 0x0660 && c <= 0x0669) || (c >= 0x06F0 && c <= 0x06F9)) return Kind::Number;
    if ((c >= 0x0590 && c <= 0x08FF) || (c >= 0xFB1D && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFC))
        return Kind::Right;
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= 0xC0 && c != 0xD7 && c != 0xF7 && c < 0x2000) ||
        (c >= 0x2C00 && c < 0xFB1D && !(c >= 0x3000 && c <= 0x3004)))
        return Kind::Left;
    return Kind::Neutral;
}
uint32_t mirrored(uint32_t c) {
    static constexpr uint32_t kPairs[][2] = {{'(', ')'}, {'[', ']'}, {'{', '}'}, {'<', '>'}, {0xAB, 0xBB}, {0x2039, 0x203A}};
    for (const auto& p : kPairs) {
        if (c == p[0]) return p[1];
        if (c == p[1]) return p[0];
    }
    return c;
}

}  // namespace

std::vector<uint32_t> visual_order(const std::string& line) {
    std::vector<uint32_t> text;
    bool any_right = false, right = false, decided = false;  // `right`: the line's own direction
    for (size_t i = 0; i < line.size();) {
        const uint32_t c = next_codepoint(line, i);
        if (is_mark(c)) continue;
        const Kind k = kind(c);
        any_right = any_right || k == Kind::Right;
        if (!decided && (k == Kind::Left || k == Kind::Right)) {
            decided = true;
            right = k == Kind::Right;
        }
        text.push_back(c);
    }
    text = join(text);
    const auto seen = [](std::vector<uint32_t> all) {
        all.erase(std::remove_if(all.begin(), all.end(), is_side), all.end());
        return all;
    };
    if (!any_right || text.empty()) return seen(std::move(text));

    // Even levels run left to right, odd ones the other way.
    const size_t n = text.size();
    const int base = right ? 1 : 0;
    std::vector<Kind> kinds(n);
    for (size_t i = 0; i < n; ++i) kinds[i] = kind(text[i]);
    // "3.5", "1,000" and "10:30" are one number.
    for (size_t i = 1; i + 1 < n; ++i)
        if (kinds[i] == Kind::Neutral && kinds[i - 1] == Kind::Number && kinds[i + 1] == Kind::Number &&
            (text[i] == '.' || text[i] == ',' || text[i] == ':' || text[i] == '/'))
            kinds[i] = Kind::Number;
    std::vector<int> levels(n);
    Kind strong = right ? Kind::Right : Kind::Left;
    for (size_t i = 0; i < n; ++i) {
        if (kinds[i] == Kind::Left || kinds[i] == Kind::Right) strong = kinds[i];
        if (kinds[i] == Kind::Number && strong == Kind::Left) kinds[i] = Kind::Left;
    }
    const auto side = [&](size_t i) { return kinds[i] == Kind::Left ? Kind::Left : Kind::Right; };
    for (size_t i = 0; i < n;) {
        if (kinds[i] != Kind::Neutral) {
            levels[i] = kinds[i] == Kind::Right ? 1 : kinds[i] == Kind::Number ? 2 : base ? 2 : 0;
            ++i;
            continue;
        }
        size_t end = i;
        while (end < n && kinds[end] == Kind::Neutral) ++end;
        const Kind edge = right ? Kind::Right : Kind::Left;
        const Kind before = i > 0 ? side(i - 1) : edge, after = end < n ? side(end) : edge;
        const int level = before != after ? base : before == Kind::Right ? 1 : base ? 2 : 0;
        for (; i < end; ++i) levels[i] = level;
    }
    for (size_t i = 0; i < n; ++i)
        if (levels[i] % 2) text[i] = mirrored(text[i]);
    for (int level = 2; level >= 1; --level)
        for (size_t i = 0; i < n;) {
            size_t end = i;
            while (end < n && levels[end] >= level) ++end;
            std::reverse(text.begin() + static_cast<std::ptrdiff_t>(i), text.begin() + static_cast<std::ptrdiff_t>(end));
            // The levels move with their characters.
            std::reverse(levels.begin() + static_cast<std::ptrdiff_t>(i), levels.begin() + static_cast<std::ptrdiff_t>(end));
            i = std::max(end, i + 1);
        }
    return seen(std::move(text));
}

}  // namespace ui
