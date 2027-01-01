#include "app/player_view.h"

#include <algorithm>
#include <cstdio>

#include "player/yuv.h"
#include "app/sound_menu.h"
#include "ui/arabic.h"
#include "ui/theme.h"
#include "ui/utf8.h"
#include "ui/words.h"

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

std::string speed_text(int percent) {
    std::string text = std::to_string(percent / 100);
    if (const int rest = percent % 100) {
        text += rest < 10 ? ".0" : ".";
        text += std::to_string(rest % 10 ? rest : rest / 10);
    }
    return text + "x";
}

std::vector<std::pair<std::string, std::string>> facts_lines(const PlayerFacts& f) {
    const auto text = [](const char* format, auto... values) {
        char line[160];
        std::snprintf(line, sizeof line, format, values...);
        return std::string(line);
    };
    const auto number = [](uint64_t n) { return static_cast<unsigned long>(n); };
    const auto mb = [](uint64_t bytes) { return static_cast<double>(bytes) / (1 << 20); };
    const auto seconds = [](uint64_t ms) { return static_cast<double>(ms) / 1000; };
    std::string picture = text("%ux%u", f.width, f.height);
    if (f.pictures_a_second > 0) picture += text(", %.2f a second", f.pictures_a_second);
    if (f.kbit_a_second > 0) picture += text(", %.1f Mbit/s", static_cast<double>(f.kbit_a_second) / 1000);
    std::string drawing = f.draw_ms > 0 ? text("%.1f ms, copying %.1f, decoding %.1f", f.draw_ms, f.copy_ms, f.decode_ms) : "not measured yet";
    if (f.draw_ms > 0 && f.pictures_a_second > 0) drawing += text(", of %.1f", 1000 / f.pictures_a_second);
    if (!f.colors.empty()) drawing += ", " + f.colors;
    return {{"File", f.first_picture_ms ? f.container + text(", first picture after %.1f s", seconds(f.first_picture_ms)) : f.container},
            {"Video", f.video},
            {"Picture", picture},
            {"Sound", f.sound},
            {"Subtitles", f.subtitles},
            {"Read ahead", text("%.1f s of pictures, %.1f s of sound, %.1f MB", seconds(f.ahead_video_ms), seconds(f.ahead_sound_ms), mb(f.ahead_bytes))},
            {"Shown", text("%u, %u dropped, %u stalls, %u new decoders", f.shown, f.dropped, f.stalls, f.recoveries)},
            {"Sync", (f.has_sync ? text("picture %+d ms", f.sync_ms) : f.paused ? "paused" : "nothing to compare with") +
                         (f.sound_delay_ms ? ", sound " + delay_text(f.sound_delay_ms) : "") + (f.speed != 100 ? ", speed " + speed_text(f.speed) : "")},
            {"Drawing", drawing},
            {f.torrent.empty() ? "Network" : "Torrent", !f.torrent.empty() ? f.torrent : text("%u requests, %u failed, %.1f MB", f.requests, f.failures, mb(f.bytes))},
            {"Free memory", text("%lu MB, for video %lu MB", number(f.free_application >> 20), number(f.free_video >> 20))}};
}

void draw_player_facts(Canvas& c, const Font& font, const PlayerFacts& facts) {
    c.rect(0, 0, c.width(), c.height(), kBackground);
    int y = 48;
    c.text(font, 32, y, 30, kText, "Playback");
    for (const auto& [name, value] : facts_lines(facts)) {
        y += 39;
        c.text(font, 32, y, 24, kMuted, name);
        c.text(font, 210, y, 24, kText, value.empty() ? "-" : value, c.width() - 24);
    }
}

void draw_player_bar(Canvas& c, const Font& font, const PlayerBar& bar) {
    const int width = c.width(), right = width - kMargin, top = c.height() - kPlayerBar;
    c.rect(0, top, width, kPlayerBar, kBackground);
    if (arabic()) c.mirror(0, width);
    const bool hours = std::max(bar.position_ms, bar.duration_ms) >= 3600 * 1000;
    std::string time = clock(bar.position_ms, hours);
    if (bar.duration_ms) time += " / " + clock(bar.duration_ms, hours);
    const int time_x = right - Canvas::measure(font, 30, time);
    c.text(font, time_x, top + 48, 30, bar.seeking ? kBusy : kText, time);
    c.text(font, kMargin, top + 48, 30, kText, bar.title, time_x - 40);

    // Time runs from left to right in every language, as the buttons do.
    c.no_mirror();
    const int track = right - kMargin;
    c.rect(kMargin, top + 72, track, 8, kLine);
    if (bar.duration_ms) {
        const auto at = static_cast<int>(static_cast<uint64_t>(track) * std::min(bar.position_ms, bar.duration_ms) /
                                         bar.duration_ms);
        c.rect(kMargin, top + 72, at, 8, kAccent);
        for (const uint64_t mark : bar.marks)
            if (mark < bar.duration_ms) c.rect(kMargin + static_cast<int>(static_cast<uint64_t>(track) * mark / bar.duration_ms) - 1, top + 72, 3, 8, kBackground);
        c.rect(kMargin + at - 4, top + 64, 8, 24, bar.seeking ? kBusy : kText);
    }
    if (arabic()) c.mirror(0, width);
    int x = kMargin;
    const auto hint = [&](const char* button, const std::string& meaning, int most) {
        x = c.text(font, x, top + 128, 24, kText, tr(button));
        x = c.text(font, x + 10, top + 128, 24, kMuted, tr(meaning), x + 10 + most) + 32;
    };
    hint("Cross", bar.paused ? "Resume" : "Pause", 200);
    hint("Left/Right", "10 s", 100);
    hint("L1/R1", "1 min", 100);
    hint("Square", "Sound: " + bar.sound, 175);
    hint("Triangle", "Subtitles: " + bar.subtitles, 175);
    hint("L2/R2", "Speed " + speed_text(bar.speed), 160);
    if (bar.sources) hint("R3", "Sources", 100);
    hint("Options", "Details", 100);
    hint("Circle", "Stop", 100);
    if (!bar.note.empty()) {
        c.text(font, kMargin, top + 164, 24, kBusy, tr(bar.note), right);
    } else if (!bar.chapter.empty()) {
        x = c.text(font, kMargin, top + 164, 24, kText, tr("Up/Down"));
        c.text(font, x + 10, top + 164, 24, kMuted, line_start() + tr("Chapter") + " " + isolated(bar.chapter), right);
    }
    c.no_mirror();
}

void draw_skip(Canvas& c, const Font& font, const std::string& what) {
    constexpr int kHigh = 60, kPad = 28, kAboveBar = 220;  // room for three lines of subtitles
    const std::string button = tr("Up"), text = tr(what);
    const int wide = Canvas::measure(font, 26, button) + 14 + Canvas::measure(font, 26, text) + 2 * kPad;
    const int y = c.height() - kPlayerBar - kAboveBar - kHigh;
    if (arabic()) c.mirror(0, c.width());
    int x = c.width() - kMargin - wide;
    c.rect(x, y, wide, kHigh, kBackground);
    c.rect(x, y + kHigh - 4, wide, 4, kAccent);
    x = c.text(font, x + kPad, y + 39, 26, kText, button);
    c.text(font, x + 14, y + 39, 26, kText, text);
    c.no_mirror();
}

void draw_paused(Canvas& c, const Font& font, const FilmAbout& about, const PlayerBar& bar) {
    constexpr int kGap = 48, kBetween = 40;
    const int bottom = c.height() - kPlayerBar, right = c.width() * 2 / 3;
    if (arabic()) c.mirror(0, c.width());
    c.shade(0, 0, c.width(), bottom, kBackground, 245, 40, true);
    int x = kMargin;
    if (about.poster) {
        c.image(x, bottom - kBetween - about.poster->height, *about.poster);
        x += about.poster->width + kGap;
    }
    // From the lowest line upwards: the place of the first one depends on the others.
    std::vector<std::string> text = Canvas::wrap(font, 26, about.description, right - x, 4);
    int y = bottom - kBetween - 12 - static_cast<int>(text.size()) * 38;
    for (size_t i = 0; i < text.size(); ++i) c.text(font, x, y + static_cast<int>(i + 1) * 38, 26, kText, text[i], right);
    std::string left;
    if (const uint64_t minutes = bar.duration_ms > bar.position_ms ? (bar.duration_ms - bar.position_ms + 30000) / 60000 : 0; minutes > 0)
        left = tr(std::to_string(minutes) + " min left");
    std::string facts = about.facts;
    if (!left.empty()) facts += (facts.empty() ? "" : "  \u00b7  ") + left;
    if (!facts.empty()) c.text(font, x, y, 28, kBusy, line_start() + facts, right), y -= 50;
    if (!about.episode.empty()) c.text(font, x, y, 34, kText, about.episode, right), y -= 62;
    if (about.logo) c.image(x, y + 12 - about.logo->height, *about.logo);
    else c.text(font, x, y, 60, kText, about.name.empty() ? bar.title : about.name, c.width() - kMargin);
    c.text(font, x, about.logo ? y - 12 - about.logo->height : y - 76, 28, kMuted, tr("Paused"));
    c.no_mirror();
}

void draw_player_page(Canvas& c, const Font& font, const std::string& title, const std::string& text,
                      const std::string& detail, bool error, bool another, const FilmAbout* about) {
    c.rect(0, 0, c.width(), c.height(), kBackground);
    if (about && about->background) {
        c.image(0, 0, *about->background);
        c.shade(0, 0, c.width(), c.height(), kBackground, 110, 225);
    }
    if (arabic()) c.mirror(0, c.width());
    const int right = c.width() - kMargin;
    int y = c.height() / 2 - 80;
    if (about && about->logo) {
        c.image(kMargin, y - (about->episode.empty() ? 0 : 54) - about->logo->height + 8, *about->logo);
        c.text(font, kMargin, y, 36, kText, about->episode, right);
    } else {
        c.text(font, kMargin, y, 48, kText, title, right);
    }
    c.text(font, kMargin, y += 64, 34, error ? kBad : kMuted, tr(text), right);
    y += 20;
    // The first line is the reason, the others are for those who look for it.
    const size_t end = std::min(detail.find('\n'), detail.size());
    for (const auto& line : Canvas::wrap(font, 24, tr(detail.substr(0, end)) + detail.substr(end), right - kMargin, 5))
        c.text(font, kMargin, y += 34, 24, kFaint, line, right);
    int x = kMargin;
    const auto hint = [&](const char* button, const char* meaning) {
        x = c.text(font, x, c.height() - 60, 26, kText, tr(button));
        x = c.text(font, x + 12, c.height() - 60, 26, kMuted, tr(meaning)) + 48;
    };
    hint("Circle", error ? "Back" : "Stop");
    if (another) hint("Triangle", "Another source");
    c.no_mirror();
}

void draw_subtitle(ui::Canvas& c, const ui::Font& font, const std::string& text, int x, int y, int width,
                   int height, int percent, bool top, ui::Color color, bool box) {
    constexpr int kOutline = 2;
    bool marks = false;  // they need room between the lines
    for (size_t i = 0; i < text.size() && !marks;) marks = ui::is_over_letter(ui::next_codepoint(text, i));
    const int kSize = 50 * percent / 100, kLine = (marks ? 72 : 58) * percent / 100;
    const int room = width - 2 * kSize;
    const auto lines = ui::Canvas::wrap(font, kSize, text, room);
    int base = top ? y + kLine : y + height - kSize - static_cast<int>(lines.size() - 1) * kLine;
    for (const std::string& line : lines) {
        const int left = std::max(x, x + (width - ui::Canvas::measure(font, kSize, line)) / 2);
        const int right = x + width;
        if (base > y + kSize) {
            if (box) c.rect(left - kSize / 3, base - kLine * 3 / 4, ui::Canvas::measure(font, kSize, line) + 2 * (kSize / 3), kLine, 0);
            for (const int dx : {-kOutline, kOutline})
                for (const int dy : {-kOutline, kOutline}) c.text(font, left + dx, base + dy, kSize, 0, line, right);
            c.text(font, left, base, kSize, color, line, right);
        }
        base += kLine;
    }
}

void draw_subtitle_picture(ui::Canvas& c, const player::SubtitlePicture& picture, int bottom) {
    // It belongs to the whole screen: films lose their black bars, subtitles do not move.
    const player::Rect screen = player::fit(picture.shape_w ? picture.shape_w : picture.width, picture.shape_h ? picture.shape_h : picture.height, c.width(), c.height());
    const auto along = [&](int v) { return static_cast<int>(int64_t{v} * screen.w / picture.width); };
    const auto down = [&](int v) { return static_cast<int>(int64_t{v} * screen.h / picture.height); };
    int lowest = 0;
    for (const auto& p : picture.parts) lowest = std::max(lowest, screen.y + down(p.y + p.h));
    const int up = std::max(0, lowest - bottom);
    for (const auto& p : picture.parts)
        c.indexed(screen.x + along(p.x), screen.y + down(p.y) - up, along(p.x + p.w) - along(p.x), down(p.y + p.h) - down(p.y),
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
