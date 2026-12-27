#include "app/player_view.h"

#include <algorithm>
#include <cstdio>

#include "player/yuv.h"
#include "ui/theme.h"

namespace app {
using namespace ui;
namespace {
constexpr const char* kNames[][2] = {
    {"en eng", "English"}, {"ar ara", "Arabic"}, {"fr fre fra", "French"}, {"es spa spl", "Spanish"},
    {"de ger deu", "German"}, {"it ita", "Italian"}, {"pt por pob pb", "Portuguese"}, {"nl dut nld", "Dutch"},
    {"tr tur", "Turkish"}, {"fa per fas", "Persian"}, {"ur urd", "Urdu"}, {"he heb", "Hebrew"},
    {"ru rus", "Russian"}, {"uk ukr", "Ukrainian"}, {"pl pol", "Polish"}, {"cs cze ces", "Czech"},
    {"sv swe", "Swedish"}, {"da dan", "Danish"}, {"no nor nob", "Norwegian"}, {"fi fin", "Finnish"},
    {"el gre ell", "Greek"}, {"ro rum ron", "Romanian"}, {"hu hun", "Hungarian"}, {"bg bul", "Bulgarian"},
    {"hr hrv", "Croatian"}, {"sr srp scc", "Serbian"}, {"ja jpn", "Japanese"}, {"ko kor", "Korean"},
    {"zh chi zho", "Chinese"}, {"hi hin", "Hindi"}, {"id ind", "Indonesian"}, {"vi vie", "Vietnamese"},
    {"th tha", "Thai"}, {"ms may msa", "Malay"}, {"sk slo slk", "Slovak"}, {"sl slv", "Slovenian"},
    {"bs bos", "Bosnian"}, {"mk mac mkd", "Macedonian"}, {"sq alb sqi", "Albanian"}, {"et est", "Estonian"},
    {"lv lav", "Latvian"}, {"lt lit", "Lithuanian"}, {"is ice isl", "Icelandic"}, {"ca cat", "Catalan"},
    {"eu baq eus", "Basque"}, {"gl glg", "Galician"}, {"ka geo kat", "Georgian"}, {"hy arm hye", "Armenian"},
    {"az aze", "Azerbaijani"}, {"ku kur", "Kurdish"}, {"bn ben", "Bengali"}, {"ta tam", "Tamil"},
    {"te tel", "Telugu"}, {"ml mal", "Malayalam"}, {"si sin", "Sinhala"}, {"tl tgl fil", "Filipino"},
    {"zht", "Chinese (traditional)"}, {"zhe ze", "Chinese and English"}};

std::string clock(uint64_t ms, bool hours) {
    char buffer[32];
    const auto s = static_cast<unsigned long>(ms / 1000);
    if (hours) std::snprintf(buffer, sizeof buffer, "%lu:%02lu:%02lu", s / 3600, s / 60 % 60, s % 60);
    else std::snprintf(buffer, sizeof buffer, "%lu:%02lu", s / 60, s % 60);
    return buffer;
}
}  // namespace

void draw_player_bar(Canvas& c, const Font& font, const PlayerBar& bar) {
    const int width = c.width(), right = width - kMargin, top = c.height() - kPlayerBar;
    c.rect(0, top, width, kPlayerBar, kBackground);
    const bool hours = std::max(bar.position_ms, bar.duration_ms) >= 3600 * 1000;
    std::string time = clock(bar.position_ms, hours);
    if (bar.duration_ms) time += " / " + clock(bar.duration_ms, hours);
    const int time_x = right - Canvas::measure(font, 30, time);
    c.text(font, time_x, top + 48, 30, bar.seeking ? kBusy : kText, time);
    c.text(font, kMargin, top + 48, 30, kText, bar.title, time_x - 40);

    const int track = right - kMargin;
    c.rect(kMargin, top + 72, track, 8, kLine);
    if (bar.duration_ms) {
        const auto at = static_cast<int>(static_cast<uint64_t>(track) * std::min(bar.position_ms, bar.duration_ms) /
                                         bar.duration_ms);
        c.rect(kMargin, top + 72, at, 8, kAccent);
        c.rect(kMargin + at - 4, top + 64, 8, 24, bar.seeking ? kBusy : kText);
    }
    int x = kMargin;
    const auto hint = [&](const char* button, const std::string& meaning, int most) {
        x = c.text(font, x, top + 128, 24, kText, button);
        x = c.text(font, x + 10, top + 128, 24, kMuted, meaning, x + 10 + most) + 40;
    };
    hint("Cross", bar.paused ? "Resume" : "Pause", 200);
    hint("Left/Right", "10 s", 100);
    hint("L1/R1", "1 min", 100);
    hint("Square", "Sound: " + bar.sound, 380);
    hint("Triangle", "Subtitles: " + bar.subtitles, 380);
    hint("Circle", "Stop", 100);
    if (!bar.note.empty()) c.text(font, kMargin, top + 164, 24, kBusy, bar.note, right);
}

void draw_player_page(Canvas& c, const Font& font, const std::string& title, const std::string& text,
                      const std::string& detail, bool error) {
    c.rect(0, 0, c.width(), c.height(), kBackground);
    const int right = c.width() - kMargin;
    int y = c.height() / 2 - 80;
    c.text(font, kMargin, y, 48, kText, title, right);
    c.text(font, kMargin, y += 64, 34, error ? kBad : kMuted, text, right);
    y += 20;
    for (const auto& line : Canvas::wrap(font, 24, detail, right - kMargin, 5))
        c.text(font, kMargin, y += 34, 24, kFaint, line, right);
    c.text(font, kMargin, c.height() - 60, 26, kMuted, error ? "Circle  Back" : "Circle  Stop");
}

void draw_subtitle(ui::Canvas& c, const ui::Font& font, const std::string& text, int x, int y, int width,
                   int height, int percent, bool top) {
    constexpr int kOutline = 2;
    const int kSize = 50 * percent / 100, kLine = 58 * percent / 100;
    const int room = width - 2 * kSize;
    const auto lines = ui::Canvas::wrap(font, kSize, text, room);
    int base = top ? y + kLine : y + height - kSize - static_cast<int>(lines.size() - 1) * kLine;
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

void draw_subtitle_picture(ui::Canvas& c, const player::SubtitlePicture& picture, int bottom) {
    // It belongs to the whole screen: films lose their black bars, subtitles do not move.
    const player::Rect screen = player::fit(picture.width, picture.height, c.width(), c.height());
    const auto along = [&](int v) { return static_cast<int>(int64_t{v} * screen.w / picture.width); };
    int lowest = 0;
    for (const auto& p : picture.parts) lowest = std::max(lowest, screen.y + along(p.y + p.h));
    const int up = std::max(0, lowest - bottom);
    for (const auto& p : picture.parts)
        c.indexed(screen.x + along(p.x), screen.y + along(p.y) - up, along(p.x + p.w) - along(p.x), along(p.y + p.h) - along(p.y),
                  p.pixels.data(), p.w, p.h, picture.colors.data());
}

std::string language_name(const std::string& code) {
    if (code.empty() || code == "und") return "Unknown";
    for (const auto& [codes, name] : kNames)
        if ((' ' + std::string(codes) + ' ').find(' ' + code + ' ') != std::string::npos) return name;
    // "pt-BR"
    if (const size_t dash = code.find_first_of("-_"); dash == 2 || dash == 3) return language_name(code.substr(0, dash));
    return code;
}

std::vector<std::string> language_names() {
    std::vector<std::string> names;
    for (const auto& [codes, name] : kNames) names.push_back(name);
    std::sort(names.begin(), names.end());
    return names;
}

}  // namespace app
