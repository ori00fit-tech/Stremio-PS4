#include "ui/icons.h"

#include <algorithm>
#include <array>
#include <math.h>
#include <vector>

namespace ui {
namespace {
struct Point {
    float x, y;
};
using Line = std::vector<Point>;

// In degrees, clockwise from the right.
Line arc(float x, float y, float r, float from, float to) {
    Line out;
    constexpr int kParts = 24;
    for (int i = 0; i <= kParts; ++i) {
        const float a = (from + (to - from) * static_cast<float>(i) / kParts) * 3.14159265f / 180;
        out.push_back({x + r * cosf(a), y + r * sinf(a)});
    }
    return out;
}
Line circle(float x, float y, float r) { return arc(x, y, r, 0, 360); }

// On 24 x 24.
std::vector<Line> lines(Icon icon) {
    switch (icon) {
        case Icon::Home: return {{{3, 11}, {12, 3.5f}, {21, 11}}, {{5.5f, 9.5f}, {5.5f, 20}, {18.5f, 20}, {18.5f, 9.5f}}, {{10, 20}, {10, 14}, {14, 14}, {14, 20}}};
        case Icon::Discover: return {circle(12, 12, 9), {{15.8f, 8.2f}, {13.4f, 13.4f}, {8.2f, 15.8f}, {10.6f, 10.6f}, {15.8f, 8.2f}}};
        case Icon::Search: return {circle(10.5f, 10.5f, 6.5f), {{15.5f, 15.5f}, {21, 21}}};
        case Icon::Library: return {{{6, 3}, {18, 3}, {18, 21}, {12, 16}, {6, 21}, {6, 3}}};
        case Icon::History: return {circle(12, 12, 9), {{12, 7}, {12, 12}, {16, 14}}};
        case Icon::Addons: return {{{4, 4}, {10, 4}, {10, 10}, {4, 10}, {4, 4}}, {{14, 4}, {20, 4}, {20, 10}, {14, 10}, {14, 4}}, {{4, 14}, {10, 14}, {10, 20}, {4, 20}, {4, 14}}, {{17, 14}, {17, 20}}, {{14, 17}, {20, 17}}};
        case Icon::Account: return {circle(12, 8, 4), arc(12, 21, 8, 180, 360)};
        case Icon::Settings: return {{{3, 6}, {12, 6}}, circle(14.5f, 6, 2.3f), {{17, 6}, {21, 6}}, {{3, 12}, {5, 12}}, circle(7.5f, 12, 2.3f), {{10, 12}, {21, 12}}, {{3, 18}, {12, 18}}, circle(14.5f, 18, 2.3f), {{17, 18}, {21, 18}}};
        case Icon::Films: return {{{3, 5}, {21, 5}, {21, 19}, {3, 19}, {3, 5}}, {{7.5f, 5}, {7.5f, 19}}, {{16.5f, 5}, {16.5f, 19}}, {{3, 12}, {7.5f, 12}}, {{16.5f, 12}, {21, 12}}};
        case Icon::Reload: return {arc(12, 12, 8, -30, 270), {{12, 1}, {15.5f, 4}, {12, 7}}};
        case Icon::Test: return {{{4, 12.5f}, {10, 18}, {20, 6}}};
        case Icon::Close: return {arc(12, 13, 8, -55, 235), {{12, 3}, {12, 12}}};
        case Icon::kCount: break;
    }
    return {};
}

float distance(Point p, Point a, Point b) {
    const float dx = b.x - a.x, dy = b.y - a.y, length = dx * dx + dy * dy;
    const float t = length > 0 ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / length, 0.0f, 1.0f) : 0.0f;
    const float ex = p.x - a.x - t * dx, ey = p.y - a.y - t * dy;
    return sqrtf(ex * ex + ey * ey);
}

using Cover = std::vector<uint8_t>;
Cover cover(Icon icon) {
    constexpr float kScale = kIconSize / 24.0f, kHalf = 0.95f;
    Cover out(size_t{kIconSize} * kIconSize);
    const auto all = lines(icon);
    for (int y = 0; y < kIconSize; ++y)
        for (int x = 0; x < kIconSize; ++x) {
            const Point p{(static_cast<float>(x) + 0.5f) / kScale, (static_cast<float>(y) + 0.5f) / kScale};
            float nearest = 100;
            for (const Line& line : all)
                for (size_t i = 1; i < line.size(); ++i) nearest = std::min(nearest, distance(p, line[i - 1], line[i]));
            out[static_cast<size_t>(y * kIconSize + x)] = static_cast<uint8_t>(std::clamp((kHalf - nearest) * kScale + 0.5f, 0.0f, 1.0f) * 255);
        }
    return out;
}
}  // namespace

void draw_icon(Canvas& canvas, Icon icon, int x, int y, Color color) {
    static std::array<Cover, static_cast<size_t>(Icon::kCount)> made;  // only by the thread that draws
    Cover& here = made[static_cast<size_t>(icon)];
    if (here.empty()) here = cover(icon);
    canvas.cover(x, y, here.data(), kIconSize, kIconSize, color);
}

}  // namespace ui
