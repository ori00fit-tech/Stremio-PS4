// Plays one stream on the whole screen.
#pragma once

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "app/chapters.h"
#include "app/player_view.h"
#include "app/settings.h"
#include "app/sound_menu.h"
#include "app/source_menu.h"
#include "app/source_watch.h"
#include "app/translation.h"
#include "player/timing.h"
#include "network/disk_cache.h"
#include "app/subtitle_menu.h"
#include "input/pad_ps4.h"
#include "network/http_ps4.h"
#include "network/web_ps4.h"
#include "platform/threads.h"
#include "player/converter_ps4.h"
#include "player/engine_ps4.h"
#include "stremio/content.h"
#include "app/experience.h"
#include "torrent/torrent.h"
#include "ui/display_ps4.h"

namespace network {
class NetworkIo;
}

namespace app {

class PlayerScreen {
public:
    PlayerScreen(ui::Display& display, const ui::Font& font, input::Pad& pad, network::HttpClient& http,
                 KeptSettings& settings)
        : display_(display), font_(font), pad_(pad), http_(http), kept_(settings), settings_(settings.now) {}

    // Is told what becomes of the film. Nothing is, when it never shows a picture.
    class Listener {
    public:
        virtual ~Listener() = default;
        virtual void started() = 0;
        virtual void at(uint64_t ms, uint64_t length_ms, bool jumped) = 0;  // about once a second
        virtual void ended(bool failed) = 0;
        // Of the add-ons, never null. They come some time after started().
        virtual std::shared_ptr<const stremio::AddonSubtitles> subtitles() = 0;
        // Those the film can go on with, as many as are known by now.
        virtual std::vector<SourceChoice> sources() { return {}; }
    };

    // Where translated subtitles stay for the next time.
    void keep_translations(const std::string& folder) { translations_ = network::DiskCache(folder, 64); }

    // Where it stays what is in the torrents that were played.
    void keep_torrents(const std::string& folder) { torrents_ = network::DiskCache(folder, 64); }

    // Returns when the user stops it or it ends; true when it was seen to its end.
    struct Sources {
        bool others = false;     // there are more to offer when this one does not carry the film
        bool by_itself = false;  // and it may be left for them without asking
        bool again = false;      // it comes after one that was left
        FilmAbout about;
    };
    bool play(const stremio::Stream& stream, const std::string& title, uint64_t start_ms, Listener& listener, Sources sources);
    bool play(const stremio::Stream& stream, const std::string& title, uint64_t start_ms, Listener& listener) { return play(stream, title, start_ms, listener, Sources()); }
    // What became of the last one.
    const Outcome& outcome() const { return outcome_; }
    // The user left the last one for another source.
    bool wants_another() const { return another_; }
    bool left_by_itself() const { return by_itself_; }
    // The address of the one that was picked to go on with, "" for none.
    const std::string& picked() const { return picked_; }

private:
    // A subtitle file of the add-on, fetched on a thread of its own.
    struct Download {
        explicit Download(network::HttpClient& http) : web(http) {}
        // `local`: a path. Only for files the user chose: an add-on must not get there.
        void run(const std::string& url, const std::string& language, bool local);
        void cancel();

        network::ConsoleWeb web;
        std::atomic<bool> cancelled{false};
        std::atomic<bool> done{false};  // then the thread touches nothing here any more
        std::vector<player::Cue> cues;
        std::vector<player::Cue> compared;  // with those of the file, when there are any
        player::Timing timing;
        std::string error;
        platform::Thread thread;  // last: it ends before the others go
    };

    // Asks the streaming server how it gets the film.
    struct ServerWatch {
        explicit ServerWatch(network::HttpClient& http) : web(http) {}
        void start(const std::string& film);
        void stop();  // does not wait for the end
        std::string text() const;  // "" before the first answer

        network::ConsoleWeb web;
        std::atomic<bool> stopped{false}, done{false};
        mutable platform::Mutex mutex{"server"};
        std::string said;
        platform::Thread thread;  // last
    };

    // Has subtitles translated a little ahead of the film.
    struct Translator {
        // For a file, or for a track, whose lines come later.
        Translator(network::HttpClient& http, const network::DiskCache& cache, const std::string& key, std::string name);
        Translator(network::HttpClient& http, const network::DiskCache& cache, std::vector<player::Cue> cues, const std::string& key, std::string name);
        void run();
        void stop();  // does not wait for the end
        void load();

        const bool live;
        network::ConsoleWeb web;
        const network::DiskCache kept;
        const std::string name;  // in there
        std::atomic<bool> stopped{false}, done{false};
        std::atomic<int64_t> position_us{0};
        std::atomic<uint32_t> version{1};  // grows with every change
        platform::Mutex mutex{"translation"};
        Translation work;
        platform::Thread thread;  // last
    };
    void drop_translator();
    void manage_translator(uint64_t now);
    void show_english();
    void translate_track();
    // The English ones to translate, or null when that is not wanted or not needed.
    const SubtitleChoice* to_translate(const std::vector<SubtitleChoice>& all) const;
    void add_translation(std::vector<SubtitleChoice>& all) const;

    // Whether it is the network that is away, and not the source.
    struct LineCheck {
        explicit LineCheck(network::HttpClient& http) : web(http) {}
        void start();
        void stop() { web.cancel(); }

        network::ConsoleWeb web;
        std::atomic<bool> done{false}, answered{false};
        platform::Thread thread;  // last
    };
    void drop_check();
    // Once the source is given up: true when the film is to go on with another one.
    bool judge(const stremio::Stream& stream, bool started, bool waiting, const torrent::Torrent* torrent, uint64_t now);
    bool line_works();  // waits for the answer

    // What the film comes from, instead of the network.
    std::unique_ptr<torrent::Torrent> start_torrent(const std::string& link);

    bool loop(const stremio::Stream& stream, const std::string& title, uint64_t start_ms, Listener& listener);
    void show_failure(const std::string& title, const std::string& error, const std::string& detail);
    void press(uint32_t pressed);
    void press_menu(uint32_t pressed);
    void jump(int64_t ms);
    void jump_to(int64_t ms);
    void open_sounds();
    void open_sources();
    bool menu_open() const { return menu_.is_open() || sounds_.is_open() || sources_.is_open(); }
    void collect_subtitles(const stremio::Stream& stream, Listener& listener);
    void show_subtitles(const SubtitleChoice& choice);
    void decide_subtitles(uint64_t now);
    void draw_menu(ui::Canvas& canvas, bool fresh);
    void draw_facts(ui::Canvas& canvas, bool fresh);
    PlayerFacts facts(const network::NetworkIo& io, const torrent::Torrent* torrent) const;
    void drop_download();
    void manage_download();
    // Those of the release that is played, to correct the times of `file`; null for none.
    const SubtitleChoice* reference_for(const SubtitleChoice& file) const;
    void compare_with_reference();
    void take_timing(uint64_t now);
    std::string sound_name() const;
    std::string subtitles_name() const;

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
    std::unique_ptr<Download> reference_;  // is compared with what is shown
    std::vector<std::pair<SubtitleChoice, double>> misfits_;  // tried by themselves, and how much was right
    bool by_user_ = false, settled_ = false;  // what is shown was picked; is the best there is
    std::unique_ptr<Translator> translator_;
    std::vector<std::unique_ptr<Translator>> translators_;  // still ending
    uint32_t translated_ = 0;  // the version that is shown
    int64_t published_us_ = 0;  // where the film was then
    uint32_t track_seen_ = 0;  // of the lines of a track
    std::string translation_name_;  // of the film, for the next time
    network::DiskCache translations_{"", 1};
    std::unique_ptr<ServerWatch> watch_;
    std::vector<std::unique_ptr<ServerWatch>> watched_;
    torrent::Memory starts_;  // outlives the torrents
    network::DiskCache torrents_{"", 1};
    std::string torrent_name_;  // of the one that plays, there; "" when it is kept already
    torrent::Hash torrent_hash_ = {};
    std::vector<std::unique_ptr<torrent::Torrent>> left_;  // still ending

    bool stop_ = false;
    bool local_ = false;  // the film is a file
    bool others_ = false, offered_ = false, another_ = false;  // sources
    bool may_change_ = false, again_ = false;  // see Sources
    bool wrong_ = false;                       // not the film, see far_too_short()
    bool by_itself_ = false;                   // another_, without a button
    SourceWatch source_watch_;
    SourceWatch::Verdict verdict_ = SourceWatch::Verdict::Fine;
    std::unique_ptr<LineCheck> check_;
    std::vector<std::unique_ptr<LineCheck>> checks_;  // still ending
    uint64_t check_at_us_ = 0;  // not before
    bool line_away_ = false;    // the last answer
    uint64_t bar_until_us_ = 0;
    int64_t target_ms_ = -1;       // where Left and Right lead to, -1: nowhere
    uint64_t target_set_us_ = 0;   // carried out a moment after the last press
    KeptSettings& kept_;
    Settings& settings_;  // in there
    SubtitleMenu menu_;
    SoundMenu sounds_;  // never two of them
    SourceMenu sources_;
    std::string playing_, picked_;  // addresses
    // What the user chose for this film, for the next source it goes on with.
    struct Wishes {
        std::string title;  // of the film, "" for none
        int speed = player::kNormalSpeed;
        std::string sound;  // language
    };
    Wishes wishes_;
    std::string sound_wish_;  // "" when none was picked
    Chapters chapters_;
    Listener* listener_ = nullptr;  // while something plays
    SubtitleChoice subtitles_;       // what is shown
    bool subtitles_decided_ = false; // by the user, or found in the language of last time
    bool more_subtitles_ = false;    // add-ons that have not answered
    bool stand_in_ = false;          // they are in another language than the wanted one
    uint64_t started_at_us_ = 0;     // the first picture
    std::string film_name_;          // all that is said about its release
    int subtitle_delay_ms_ = 0;
    std::shared_ptr<const stremio::AddonSubtitles> addon_subtitles_;  // those in the menu
    bool menu_drawn_ = false, menu_dirty_ = false;
    std::vector<uint32_t> under_menu_;  // the picture there: a paused film draws no other
    FilmAbout about_;
    uint64_t paused_at_us_ = 0;   // 0: it runs
    bool pause_drawn_ = false;    // over the picture that is shown
    bool facts_open_ = false, facts_drawn_ = false;
    std::vector<uint32_t> facts_pixels_, under_facts_;
    uint64_t first_picture_ms_ = 0;
    Outcome outcome_;
    double draw_ms_ = 0;     // for the colours of a picture, of late
    bool tone_mapped_ = false;
    uint64_t download_at_us_ = 0;  // when the chosen file is to be fetched, 0: no more
    std::string note_;             // about the subtitles
    std::string notice_;           // the same, for a moment
    uint64_t notice_until_us_ = 0;
};

}  // namespace app
