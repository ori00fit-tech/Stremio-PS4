// The language of the screens. The program itself, its log and stremio-core speak English;
// texts are only translated on their way to the screen. Platform independent.
#pragma once

#include <string>

namespace ui {

// `chosen`: "en", "ar" or "" for the language of the console.
void set_language(const std::string& chosen);
void set_console_arabic(bool arabic);
bool arabic();  // then the screens run from right to left, too

// The text in the language of the screens, or as it is when there is no translation. Also
// finds sentences with something inside, like "HTTP 404" in "Could not sign in. HTTP 404".
std::string tr(const std::string& english);

// Brackets and full stops at the ends of a Latin text stay with it inside an Arabic line.
std::string isolated(const std::string& text);

// Between the parts of a line. In Arabic they stay in order from right to left even when
// all of them are Latin.
std::string comma();
std::string dot();
// A line of such parts begins at the side where the language begins.
std::string line_start();

}  // namespace ui
