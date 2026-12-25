#pragma once

#include <string>

#include "input/pad_ps4.h"
#include "network/http_ps4.h"
#include "ui/display_ps4.h"

namespace app {

// Returns when the user leaves. `crash_report`: of the previous run, "" for none.
void run_tests(ui::Display& display, const ui::Font& font, input::Pad& pad, network::HttpClient& http,
               const std::string& crash_report);

}  // namespace app
