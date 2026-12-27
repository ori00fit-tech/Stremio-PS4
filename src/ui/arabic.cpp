#include "ui/arabic.h"

#include <algorithm>
#include <iterator>
#include <utility>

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

// A character with the marks that belong to it.
struct Letter { uint32_t c; std::vector<uint32_t> marks; };

std::vector<Letter> join(const std::vector<Letter>& in) {
    std::vector<Letter> out;
    for (size_t i = 0; i < in.size(); ++i) {
        const uint32_t c = in[i].c;
        const Forms* f = forms(c);
        const bool before = i > 0 && joins_next(in[i - 1].c) && joins_previous(c);
        const uint32_t next = i + 1 < in.size() ? in[i + 1].c : 0;
        if (c == kLam) {  // Lam and Alef become one character
            const uint32_t both = next == 0x0622 ? 0xFEF5 : next == 0x0623 ? 0xFEF7 : next == 0x0625 ? 0xFEF9
                                : next == 0x0627 ? 0xFEFB : 0;
            if (both) {
                Letter one{both + (before ? 1 : 0), in[i].marks};
                ++i;
                one.marks.insert(one.marks.end(), in[i].marks.begin(), in[i].marks.end());
                out.push_back(std::move(one));
                continue;
            }
        }
        if (!f) {
            if (!is_control(c) || is_side(c)) out.push_back(in[i]);
            continue;
        }
        const bool after = f->count == 4 && joins_previous(next);
        out.push_back({f->isolated + (before ? 1u : 0u) + (after ? 2u : 0u), in[i].marks});
    }
    return out;
}

// The classes of the Unicode bidirectional algorithm (UAX #9) that matter in one line.
// Letter: Arabic, which changes the numbers after it; Digit: 0 to 9; Eastern: \u0661\u0662\u0663.
enum class Kind { Left, Right, Letter, Digit, Eastern, Sign, Unit, Separator, Neutral };
Kind kind(uint32_t c) {
    if (is_side(c)) return c == 0x200F ? Kind::Right : Kind::Left;
    if ((c >= '0' && c <= '9') || (c >= 0x06F0 && c <= 0x06F9)) return Kind::Digit;
    if ((c >= 0x0660 && c <= 0x0669) || c == 0x066B || c == 0x066C) return Kind::Eastern;
    if (c == '+' || c == '-' || c == 0x2212) return Kind::Sign;
    if (c == ',' || c == '.' || c == '/' || c == ':' || c == 0xA0 || c == 0x060C) return Kind::Separator;
    if ((c >= '#' && c <= '%') || (c >= 0xA2 && c <= 0xA5) || c == 0xB0 || c == 0xB1 || c == 0x066A || (c >= 0x2030 && c <= 0x2034) || (c >= 0x20A0 && c <= 0x20CF))
        return Kind::Unit;
    if (c == 0x061B || c == 0x061F) return Kind::Letter;
    if ((c >= 0x0600 && c <= 0x07BF) || (c >= 0x08A0 && c <= 0x08FF) || (c >= 0xFB50 && c <= 0xFDFF && c != 0xFD3E && c != 0xFD3F) || (c >= 0xFE70 && c <= 0xFEFC))
        return Kind::Letter;
    if ((c >= 0x0590 && c <= 0x08FF) || (c >= 0xFB1D && c <= 0xFB4F)) return Kind::Right;
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == 0xAA || c == 0xB5 || c == 0xBA || (c >= 0xC0 && c != 0xD7 && c != 0xF7 && c < 0x2000) ||
        (c >= 0x2C00 && c < 0xFB1D && !(c >= 0x3000 && c <= 0x3004)))
        return Kind::Left;
    return Kind::Neutral;
}

constexpr uint32_t kPairs[][2] = {{'(', ')'}, {'[', ']'}, {'{', '}'}, {'<', '>'}, {0xAB, 0xBB}, {0x2039, 0x203A}};
constexpr size_t kBrackets = 3;  // the others only turn around
uint32_t mirrored(uint32_t c) {
    for (const auto& p : kPairs) {
        if (c == p[0]) return p[1];
        if (c == p[1]) return p[0];
    }
    return c;
}

// Rules W1 to W7: what the numbers and the signs beside them count as.
void settle_numbers(std::vector<Kind>& k, Kind edge) {
    const size_t n = k.size();
    Kind strong = edge;
    for (Kind& now : k) {
        if (now == Kind::Left || now == Kind::Right || now == Kind::Letter) strong = now;
        else if (now == Kind::Digit && strong == Kind::Letter) now = Kind::Eastern;
    }
    for (Kind& now : k)
        if (now == Kind::Letter) now = Kind::Right;
    for (size_t i = 1; i + 1 < n; ++i) {
        if (k[i - 1] != k[i + 1]) continue;
        if (k[i - 1] == Kind::Digit && (k[i] == Kind::Sign || k[i] == Kind::Separator)) k[i] = Kind::Digit;
        else if (k[i - 1] == Kind::Eastern && k[i] == Kind::Separator) k[i] = Kind::Eastern;
    }
    for (size_t i = 0; i < n;) {
        size_t end = i;
        while (end < n && k[end] == Kind::Unit) ++end;
        if (end > i && ((i > 0 && k[i - 1] == Kind::Digit) || (end < n && k[end] == Kind::Digit))) std::fill(k.begin() + static_cast<std::ptrdiff_t>(i), k.begin() + static_cast<std::ptrdiff_t>(end), Kind::Digit);
        i = end + 1;
    }
    strong = edge;
    for (Kind& now : k) {
        if (now == Kind::Sign || now == Kind::Unit || now == Kind::Separator) now = Kind::Neutral;
        if (now == Kind::Left || now == Kind::Right) strong = now;
        else if (now == Kind::Digit && strong == Kind::Left) now = Kind::Left;
    }
}

// As neighbours of neutral characters, numbers count as text from right to left.
Kind side_of(Kind k) { return k == Kind::Digit || k == Kind::Eastern ? Kind::Right : k; }

// Rule N0: both brackets of a pair take the direction of what they hold.
void settle_brackets(const std::vector<Letter>& text, std::vector<Kind>& k, Kind edge) {
    struct Pair { size_t from, to; };
    std::vector<Pair> pairs;
    std::vector<std::pair<uint32_t, size_t>> open;  // the bracket that closes, and where it began
    for (size_t i = 0; i < text.size(); ++i) {
        if (k[i] != Kind::Neutral) continue;
        for (size_t p = 0; p < kBrackets; ++p) {
            if (text[i].c == kPairs[p][0]) open.push_back({kPairs[p][1], i});
            if (text[i].c != kPairs[p][1]) continue;
            for (size_t o = open.size(); o-- > 0;) {
                if (open[o].first != text[i].c) continue;
                pairs.push_back({open[o].second, i});
                open.resize(o);
                break;
            }
        }
    }
    std::sort(pairs.begin(), pairs.end(), [](const Pair& a, const Pair& b) { return a.from < b.from; });
    for (const Pair& p : pairs) {
        bool same = false, other = false;
        for (size_t i = p.from + 1; i < p.to; ++i) {
            const Kind inside = side_of(k[i]);
            same = same || inside == edge;
            other = other || (inside != Kind::Neutral && inside != edge);
        }
        if (!same && !other) continue;
        Kind now = edge;
        if (!same) {
            Kind before = edge;
            for (size_t i = 0; i < p.from; ++i)
                if (k[i] != Kind::Neutral) before = side_of(k[i]);
            if (before != edge) now = before;
        }
        k[p.from] = k[p.to] = now;
    }
}

bool is_drawn_mark(uint32_t c) { return (c >= 0x064B && c <= 0x0655) || c == 0x0670; }

}  // namespace

bool is_over_letter(uint32_t c) { return is_drawn_mark(c); }

std::vector<uint32_t> visual_order(const std::string& line) {
    std::vector<Letter> text;
    bool any_right = false;
    Kind edge = Kind::Neutral;  // the line's own direction: that of its first letter
    for (size_t i = 0; i < line.size();) {
        const uint32_t c = next_codepoint(line, i);
        if (is_mark(c)) {
            if (is_drawn_mark(c) && !text.empty() && !is_control(text.back().c)) text.back().marks.push_back(c);
            continue;
        }
        const Kind k = kind(c);
        const bool right = k == Kind::Right || k == Kind::Letter;
        any_right = any_right || right || k == Kind::Eastern;
        if (edge == Kind::Neutral && (right || k == Kind::Left)) edge = right ? Kind::Right : Kind::Left;
        text.push_back({c, {}});
    }
    if (edge == Kind::Neutral) edge = Kind::Left;
    text = join(text);
    std::vector<uint32_t> out;
    const auto put = [&out](const Letter& l) {
        if (is_side(l.c)) return;
        out.push_back(l.c);
        out.insert(out.end(), l.marks.begin(), l.marks.end());
    };
    if (!any_right || text.empty()) {
        for (const Letter& l : text) put(l);
        return out;
    }

    const size_t n = text.size();
    std::vector<Kind> kinds(n);
    for (size_t i = 0; i < n; ++i) kinds[i] = kind(text[i].c);
    settle_numbers(kinds, edge);
    settle_brackets(text, kinds, edge);
    // Rules N1 and N2: between two of the same direction as they are, else as the line.
    for (size_t i = 0; i < n;) {
        size_t end = i;
        while (end < n && kinds[end] == Kind::Neutral) ++end;
        const Kind before = i > 0 ? side_of(kinds[i - 1]) : edge, after = end < n ? side_of(kinds[end]) : edge;
        for (; i < end; ++i) kinds[i] = before == after ? before : edge;
        ++i;
    }
    // Even levels run from left to right, odd ones the other way.
    const int base = edge == Kind::Right ? 1 : 0;
    std::vector<int> levels(n);
    std::vector<size_t> order(n);
    for (size_t i = 0; i < n; ++i) {
        levels[i] = kinds[i] == Kind::Right ? 1 : kinds[i] == Kind::Left ? 2 * base : 2;
        order[i] = i;
    }
    for (size_t i = n; i-- > 0 && (text[i].c == ' ' || is_side(text[i].c));) levels[i] = base;
    for (int level = 2; level >= 1; --level)
        for (size_t i = 0; i < n;) {
            size_t end = i;
            while (end < n && levels[order[end]] >= level) ++end;
            std::reverse(order.begin() + static_cast<std::ptrdiff_t>(i), order.begin() + static_cast<std::ptrdiff_t>(end));
            i = std::max(end, i + 1);
        }
    for (const size_t at : order) {
        if (levels[at] % 2) text[at].c = mirrored(text[at].c);
        put(text[at]);
    }
    return out;
}

}  // namespace ui
