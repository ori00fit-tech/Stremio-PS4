// The console's own on-screen keyboard.
#pragma once

#include <functional>
#include <string>

namespace input {

enum class KeyboardResult { Done, Cancelled, Failed };

// Lets the user edit `text` (UTF-8). `redraw` has to show a picture: the console draws
// the keyboard over it. With `secret` the characters are hidden. On Failed, `error`
// explains and `text` is unchanged.
KeyboardResult edit_text(const std::string& title, bool secret, std::string& text, std::string& error,
                         const std::function<void()>& redraw);

}  // namespace input
