#include "app/chapters.h"

#include <algorithm>
#include <initializer_list>

namespace app {
namespace {
constexpr uint64_t kShortest = 1000, kAgain = 4000;  // ms
// Shorter ones are left out faster than one finds the button, longer ones are more than that.
constexpr uint64_t kShortestSkip = 10 * 1000, kLongestSkip = 6 * 60 * 1000;
constexpr size_t kMost = 300;

// Small letters and single spaces, without what stands around: "[ Opening 1 ]" is "opening".
std::string plain(const std::string& name) {
    std::string out;
    for (const char c : name) {
        const char small = c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c;
        const bool letter = (small >= 'a' && small <= 'z') || static_cast<unsigned char>(c) >= 0x80;
        if (letter) out += small;
        else if (!out.empty() && out.back() != ' ') out += ' ';
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}

const char* what_of(const std::string& name) {
    const std::string text = plain(name);
    const auto is = [&](std::initializer_list<const char*> names) {
        return std::any_of(names.begin(), names.end(), [&](const char* n) { return text == n; });
    };
    if (is({"op", "ncop", "opening", "opening theme", "opening credits", "opening titles", "opening song", "opening sequence", "intro", "intro start", "title sequence", "main title", "main titles",
            "title credits", "titles", "theme song", "g\u00e9n\u00e9rique", "g\u00e9n\u00e9rique de d\u00e9but", "vorspann", "\u0627\u0644\u0645\u0642\u062f\u0645\u0629", "\u0634\u0627\u0631\u0629 \u0627\u0644\u0628\u062f\u0627\u064a\u0629", "\u30aa\u30fc\u30d7\u30cb\u30f3\u30b0"}))
        return "Skip the opening";
    if (is({"recap", "previously", "previously on", "last time", "r\u00e9sum\u00e9", "\u0645\u0644\u062e\u0635"})) return "Skip the recap";
    if (is({"ed", "nced", "ending", "ending theme", "ending credits", "ending song", "end credits", "closing credits", "credits", "credits start", "outro", "g\u00e9n\u00e9rique de fin", "abspann",
            "\u0634\u0627\u0631\u0629 \u0627\u0644\u0646\u0647\u0627\u064a\u0629", "\u30a8\u30f3\u30c7\u30a3\u30f3\u30b0"}))
        return "Skip the credits";
    return "";
}
}  // namespace

Chapters::Chapters(std::vector<player::Chapter> all, uint64_t length_ms) : length_ms_(length_ms) {
    std::stable_sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.start_us < b.start_us; });
    for (auto& c : all) {
        uint64_t from = c.start_us > 0 ? static_cast<uint64_t>(c.start_us) / 1000 : 0;
        if (from < kShortest) from = 0;  // the sound often begins a moment before the pictures
        if ((length_ms > 0 && from + kShortest > length_ms) || all_.size() >= kMost) break;
        // Some files have the same ones twice, or one for everything around the others.
        if (!all_.empty() && from < all_.back().from_ms + kShortest) all_.pop_back();
        for (char& letter : c.title)
            if (static_cast<unsigned char>(letter) < ' ') letter = ' ';
        all_.push_back({from, c.end_us > c.start_us ? static_cast<uint64_t>(c.end_us) / 1000 : length_ms, std::move(c.title)});
    }
    for (size_t i = 0; i < all_.size(); ++i) {
        const uint64_t most = i + 1 < all_.size() ? all_[i + 1].from_ms : length_ms;
        // Small gaps belong to nobody: one does not want to see them after a jump.
        if (all_[i].to_ms > most || all_[i].to_ms + kAgain > most) all_[i].to_ms = most;
    }
    if (all_.size() < 2) all_.clear();  // the film as a whole
}

int Chapters::at(uint64_t ms) const {
    const auto after = std::upper_bound(all_.begin(), all_.end(), ms, [](uint64_t t, const Part& p) { return t < p.from_ms; });
    return static_cast<int>(after - all_.begin()) - 1;
}

std::vector<uint64_t> Chapters::marks() const {
    std::vector<uint64_t> out;
    for (const auto& p : all_)
        if (p.from_ms > 0) out.push_back(p.from_ms);
    return out;
}

std::string Chapters::name_at(uint64_t ms) const {
    const int i = at(ms);
    if (i < 0) return "";
    const std::string& name = all_[static_cast<size_t>(i)].name;
    return std::to_string(i + 1) + "/" + std::to_string(all_.size()) + (name.empty() ? "" : ": " + name);
}

int64_t Chapters::next(uint64_t ms) const {
    const auto i = static_cast<size_t>(at(ms) + 1);
    return i < all_.size() ? static_cast<int64_t>(all_[i].from_ms) : -1;
}

int64_t Chapters::previous(uint64_t ms) const {
    int i = at(ms);
    if (i > 0 && ms < all_[static_cast<size_t>(i)].from_ms + kAgain) --i;
    return i < 0 ? (all_.empty() ? -1 : 0) : static_cast<int64_t>(all_[static_cast<size_t>(i)].from_ms);
}

Chapters::Skip Chapters::skip_at(uint64_t ms) const {
    const int i = at(ms);
    if (i < 0) return {};
    const Part& p = all_[static_cast<size_t>(i)];
    // Not for its last moments: the jump would take longer.
    if (p.to_ms < p.from_ms + kShortestSkip || p.to_ms > p.from_ms + kLongestSkip || ms + kAgain > p.to_ms) return {};
    const char* const what = what_of(p.name);
    return *what ? Skip{what, p.from_ms, p.to_ms} : Skip{};
}

}  // namespace app
