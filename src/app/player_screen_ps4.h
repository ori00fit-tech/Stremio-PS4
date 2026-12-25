// Plays one stream on the whole screen.
#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "app/player_view.h"
#include "input/pad_ps4.h"
#include "network/http_ps4.h"
#include "network/web_ps4.h"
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

    // Is told what becomes of the film. Nothing is, when it never shows a picture.
    class Listener {
    public:
        virtual ~Listener() = default;
        virtual void started() = 0;
        virtual void at(uint64_t ms, uint64_t length_ms, bool jumped) = 0;  // about once a second
        virtual void ended(bool failed) = 0;
    };

    // Returns when the user stops it or it ends.
    void play(const stremio::Stream& stream, const std::string& title, uint64_t start_ms, Listener& listener);

private:
    // A subtitle file of the add-on, fetched on a thread of its own.
    struct Download {
        explicit Download(network::HttpClient& http) : web(http) {}
        void run(const std::string& url, const std::string& language);
        void cancel();

        network::ConsoleWeb web;
        std::atomic<bool> cancelled{false};
        std::atomic<bool> done{false};  // then the thread touches nothing here any more
        std::vector<player::Cue> cues;
        std::string error;
        platform::Thread thread;  // last: it ends before the others go
    };

    void loop(const stremio::Stream& stream, const std::string& title, uint64_t start_ms, Listener& listener);
    void show_failure(const std::string& title, const std::string& error, const std::string& detail);
    void press(uint32_t pressed, const stremio::Stream& stream);
    void jump(int64_t ms);
    void next_sound();
    void next_subtitles(const stremio::Stream& stream);
    void drop_download();
    void manage_download(const stremio::Stream& stream);
    std::string sound_name() const;
    std::string subtitles_name(const stremio::Stream& stream) const;

    ui::Display& display_;
    const ui::Font& font_;
    input::Pad& pad_;
    network::HttpClient& http_;
    player::Engine player_;
    player::Converter converter_;
    // Nobody waits for one that is not wanted any more: the console may take half a
    // minute to end a request. It is put aside until it is done.
    std::unique_ptr<Download> download_;
    std::vector<std::unique_ptr<Download>> dropped_;

    bool stop_ = false;
    uint64_t bar_until_us_ = 0;
    int64_t target_ms_ = -1;       // where Left and Right lead to, -1: nowhere
    uint64_t target_set_us_ = 0;   // carried out a moment after the last press
    int file_subtitles_ = -1;      // number in Stream::subtitles, -1: none
    uint64_t download_at_us_ = 0;  // when the chosen file is to be fetched, 0: no more
    std::string note_;             // about the subtitles
};

}  // namespace app
