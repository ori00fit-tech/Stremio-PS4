#include "app/m0_screen.h"

#include <algorithm>
#include <cstdio>

namespace app {
namespace {

constexpr ui::Color kBackground = 0x0F0D20, kCard = 0x1B1836, kCardSelected = 0x2C2660,
                    kAccent = 0x7B5BF5, kText = 0xF2F0FF, kMuted = 0x9D98C4,
                    kPass = 0x35C98A, kFail = 0xF0566A, kRunning = 0xF2B84B;

// Keeps content inside the area every TV shows.
constexpr int kMargin = 96;

ui::Color status_color(Status s) {
    switch (s) {
        case Status::Pass: return kPass;
        case Status::Fail: return kFail;
        case Status::Running:
        case Status::Incomplete: return kRunning;
        case Status::Idle: break;
    }
    return kMuted;
}

const char* status_text(Status s) {
    switch (s) {
        case Status::Pass: return "PASS";
        case Status::Fail: return "FAIL";
        case Status::Running: return "RUNNING";
        case Status::Incomplete: return "INCOMPLETE";
        case Status::Idle: break;
    }
    return "NOT RUN";
}

int draw_hints(ui::Canvas& c, const ui::Font& font, int x, int y, const std::vector<Hint>& hints) {
    for (const Hint& h : hints) {
        x = c.text(font, x, y, 30, kText, h.button);
        x = c.text(font, x + 14, y, 30, kMuted, h.action) + 52;
    }
    return x;
}

std::string clock(uint64_t ms) {
    char buffer[32];
    const unsigned long s = static_cast<unsigned long>(ms / 1000);
    if (s >= 3600)
        std::snprintf(buffer, sizeof buffer, "%lu:%02lu:%02lu", s / 3600, s / 60 % 60, s % 60);
    else
        std::snprintf(buffer, sizeof buffer, "%lu:%02lu", s / 60, s % 60);
    return buffer;
}

}  // namespace

void draw_home(ui::Canvas& c, const ui::Font& font, const std::vector<TestCard>& cards,
               int selected, const std::string& log_path, const std::string& note) {
    const int width = c.width(), right = width - kMargin;
    c.rect(0, 0, width, c.height(), kBackground);
    c.text(font, kMargin, 122, 60, kText, "Stremio PS4");
    c.text(font, kMargin, 172, 32, kMuted, "M0.4 tracks, subtitles, 10 bits");
    c.text(font, right - ui::Canvas::measure(font, 24, note), 172, 24, kMuted, note, right);

    constexpr int kTop = 200, kHeight = 122, kGap = 8, kVisible = 6;
    const size_t first = static_cast<size_t>(std::max(0, selected - kVisible + 1));
    for (size_t i = first; i < cards.size() && i < first + kVisible; ++i) {
        const TestCard& card = cards[i];
        const int y = kTop + static_cast<int>(i - first) * (kHeight + kGap);
        const bool focus = static_cast<int>(i) == selected;
        c.rect(kMargin, y, right - kMargin, kHeight, focus ? kCardSelected : kCard);
        if (focus) c.rect(kMargin, y, 8, kHeight, kAccent);

        const char* label = status_text(card.status);
        const int label_x = right - 32 - ui::Canvas::measure(font, 32, label);
        c.text(font, label_x, y + 40, 32, status_color(card.status), label);
        c.text(font, kMargin + 36, y + 40, 34, kText, card.title, label_x - 24);
        for (size_t k = 0; k < card.lines.size() && k < 3; ++k)
            c.text(font, kMargin + 36, y + 66 + static_cast<int>(k) * 24, 22, kMuted,
                   card.lines[k], right - 32);
    }
    const int y = c.height() - 62;
    const int end = draw_hints(c, font, kMargin, y,
                               {{"Up/Down", "Select"}, {"Cross", "Run"}, {"Triangle", "Run the 4 new tests, no network"}, {"Options", "Exit"}});
    const int log_x = right - ui::Canvas::measure(font, 24, log_path);
    c.text(font, std::max(end, log_x), y, 24, kMuted, log_path, right);
}

void draw_subtitle(ui::Canvas& c, const ui::Font& font, const std::string& text, int x, int y, int width,
                   int height) {
    constexpr int kSize = 50, kLine = 58, kOutline = 2;
    const int room = width - 2 * kSize;
    std::vector<std::string> lines;
    for (size_t at = 0; at <= text.size() && !text.empty();) {
        const size_t end = std::min(text.find('\n', at), text.size());
        std::string line;
        for (size_t word = at; word < end;) {
            const size_t next = std::min(text.find(' ', word), end);
            const std::string longer = line.empty() ? text.substr(word, next - word)
                                                    : line + ' ' + text.substr(word, next - word);
            if (!line.empty() && ui::Canvas::measure(font, kSize, longer) > room) {
                lines.push_back(line);
                line = text.substr(word, next - word);
            } else {
                line = longer;
            }
            word = next + 1;
        }
        lines.push_back(line);
        at = end + 1;
    }
    int base = y + height - kSize - static_cast<int>(lines.size() - 1) * kLine;
    for (const std::string& line : lines) {
        const int left = std::max(x, x + (width - ui::Canvas::measure(font, kSize, line)) / 2);
        const int right = x + width;
        if (base > y + kSize) {
            for (const int dx : {-kOutline, kOutline})
                for (const int dy : {-kOutline, kOutline}) c.text(font, left + dx, base + dy, kSize, 0, line, right);
            c.text(font, left, base, kSize, 0xFFFFFF, line, right);
        }
        base += kLine;
    }
}

void draw_player_bar(ui::Canvas& c, const ui::Font& font, uint64_t position_ms,
                     uint64_t duration_ms, bool paused, const std::string& stats) {
    const int width = c.width(), right = width - kMargin, top = c.height() - kPlayerBarHeight;
    c.rect(0, top, width, kPlayerBarHeight, kBackground);
    const int track = right - kMargin;
    c.rect(kMargin, top + 16, track, 6, 0x3A3568);
    if (duration_ms > 0) {
        const uint64_t at = std::min(position_ms, duration_ms);
        c.rect(kMargin, top + 16, static_cast<int>(static_cast<uint64_t>(track) * at / duration_ms),
               6, kAccent);
    }
    std::string time = clock(position_ms) + " / " + clock(duration_ms);
    if (paused) time += "   Paused";
    c.text(font, kMargin, top + 64, 30, kText, time);
    c.text(font, right - ui::Canvas::measure(font, 24, stats), top + 62, 24, kMuted, stats, right);
    draw_hints(c, font, kMargin, top + 102,
               {{"Cross", paused ? "Resume" : "Pause"}, {"Left/Right", "Seek 5 s"},
                {"Square", "Sound"}, {"Triangle", "Subtitles"},
                {"Circle", "Finish test"}});
}

}  // namespace app
