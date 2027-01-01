// Colours and measures shared by all screens.
#pragma once

#include "ui/canvas.h"

namespace ui {

constexpr Color kBackground = 0x0F0D20, kCard = 0x1B1836, kCardFocus = 0x2C2660, kLine = 0x3A3568,
                kAccent = 0x7B5BF5, kText = 0xF2F0FF, kMuted = 0x9D98C4, kFaint = 0x5F5A85,
                kGood = 0x35C98A, kBad = 0xF0566A, kBusy = 0xF2B84B;

// Keeps content inside the area every TV shows.
constexpr int kMargin = 96;
constexpr int kRound = 14;  // corners of pictures and cards

}  // namespace ui
