// The signs of the menu, drawn from lines and arcs: no picture files.
#pragma once

#include "ui/canvas.h"

namespace ui {

enum class Icon { Home, Discover, Search, Library, History, Addons, Account, Settings, Films, Reload, Test, Close, kCount };

constexpr int kIconSize = 40;
void draw_icon(Canvas& canvas, Icon icon, int x, int y, Color color);

}  // namespace ui
