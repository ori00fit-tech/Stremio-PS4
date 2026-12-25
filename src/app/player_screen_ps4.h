// Plays one stream on the whole screen.
#pragma once

#include <string>
#include <vector>

#include "app/player_view.h"
#include "input/pad_ps4.h"
#include "network/http_ps4.h"
#include "network/web.h"
#include "platform/threads.h"
#include "player/converter_ps4.h"
#include "player/engine_ps4.h"
#include "stremio/content.h"
#include "ui/display_ps4.h"

namespace app {

class PlayerScreen {
public:
    PlayerScreen(ui::Display& display, const ui::Font& font, input::Pad& pad, network::HttpClient& http)
        : display_(display), font_(font), pad_(pad), http_(http) {}

    // Returns when the user stops it or it ends.
    void play(const stremio::Stream& stream, const std::string& title);

private:
    // A subtitle file of the add-on, fetched on a thread of its own.
    struct Download {
        platform::Thread thread;
        platform::Mutex mutex{"subtitles"};
        bool done = false;
        std::vector<player::Cue> cues;
        std::string error;
    };

    void loop(const stremio::Stream& stream, const std::string& title);
    void show_failure(const std::string& title, const std::string& error, const std::string& detail);
    void press(uint32_t pressed, const stremio::Stream& stream);
    void jump(int64_t ms);
    void next_sound();
    void next_subtitles(const stremio::Stream& stream);
    void start_download(const stremio::Subtitles& subtitles);
    void take_download();
    std::string sound_name() const;
    std::string subtitles_name(const stremio::Stream& stream) const;

    ui::Display& display_;
    const ui::Font& font_;
    input::Pad& pad_;
    network::HttpClient& http_;
    player::Engine player_;
    player::Converter converter_;
    Download download_;

    bool stop_ = false;
    uint64_t bar_until_us_ = 0;
    int64_t target_ms_ = -1;       // where Left and Right lead to, -1: nowhere
    uint64_t target_set_us_ = 0;   // carried out a moment after the last press
    int file_subtitles_ = -1;      // number in Stream::subtitles, -1: none
    bool downloading_ = false;
    std::string note_;             // about the subtitles
};

}  // namespace app
