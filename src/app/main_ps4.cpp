#include <orbis/Pad.h>
#include <orbis/SystemService.h>
#include <orbis/libkernel.h>

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

#include "app/crash_ps4.h"
#include "app/log.h"
#include "app/player_screen_ps4.h"
#include "app/shell.h"
#include "app/start_guard.h"
#include "app/test_screen_ps4.h"
#include "input/keyboard_ps4.h"
#include "input/pad_ps4.h"
#include "network/web_ps4.h"
#include "platform/files.h"
#include "platform/rust_ps4.h"
#include "platform/memory_ps4.h"
#include "stremio/service.h"
#include "ui/display_ps4.h"
#include "ui/image_loader.h"
#include "ui/words.h"

namespace {

using app::Button;

constexpr struct { uint32_t bit; Button button; bool repeats; } kButtons[] = {
    {ORBIS_PAD_BUTTON_UP, Button::Up, true},         {ORBIS_PAD_BUTTON_DOWN, Button::Down, true},
    {ORBIS_PAD_BUTTON_LEFT, Button::Left, true},     {ORBIS_PAD_BUTTON_RIGHT, Button::Right, true},
    {ORBIS_PAD_BUTTON_L1, Button::L1, true},         {ORBIS_PAD_BUTTON_R1, Button::R1, true},
    {ORBIS_PAD_BUTTON_CROSS, Button::Cross, false},  {ORBIS_PAD_BUTTON_CIRCLE, Button::Circle, false},
    {ORBIS_PAD_BUTTON_SQUARE, Button::Square, false}, {ORBIS_PAD_BUTTON_TRIANGLE, Button::Triangle, false},
    {ORBIS_PAD_BUTTON_OPTIONS, Button::Options, false}};

// A font that may be missing: screens stay usable by colour then.
void load_font(ui::Font& font, std::vector<uint8_t>& data, const char* path) {
    std::string file;
    if (platform::read_file(path, file)) data.assign(file.begin(), file.end());
    if (!font.load(data)) app::logf("font: cannot load %s", path);
}

// The first place that can be written to, "" when there is none.
std::string data_folder() {
    for (const char* path : {"/data/stremio-ps4", "/download0/stremio-ps4"}) {
        const std::string folder = path;
        if (platform::make_folder(folder) && platform::make_folder(folder + "/core") &&
            platform::make_folder(folder + "/web") && platform::make_folder(folder + "/images") &&
            platform::write_file(folder + "/writable", "1"))
            return folder;
    }
    return "";
}

class App {
public:
    int run();

private:
    void act(const app::Shell::Action& action);
    void draw();

    ui::Display display_;
    ui::Font font_, fallback_;
    std::vector<uint8_t> font_data_, fallback_data_;
    input::Pad pad_;
    network::HttpClient http_;
    std::unique_ptr<app::PlayerScreen> player_;
    std::unique_ptr<stremio::Service> service_;
    std::unique_ptr<ui::ImageLoader> images_;
    std::unique_ptr<app::Shell> shell_;
    std::string crash_report_;
    std::string folder_;   // of the data, "" when there is none
    std::string address_;  // typed last, to correct it
    std::unique_ptr<app::KeptSettings> settings_;
    std::unique_ptr<app::StartGuard> guard_;
    bool redraw_ = true, exit_ = false;
    uint64_t draws_ = 0, draw_us_ = 0, slowest_us_ = 0;
    uint64_t late_ = 0, update_us_ = 0, slowest_update_us_ = 0;  // `late_`: did not make it for the next picture of the television
};

void App::draw() {
    const uint64_t start = platform::now_us();
    auto canvas = display_.canvas();
    shell_->draw(canvas);
    const uint64_t took = platform::now_us() - start;
    display_.present(true);
    ++draws_;
    draw_us_ += took;
    slowest_us_ = std::max(slowest_us_, took);
    late_ += took + update_us_ > 16600;
}

void App::act(const app::Shell::Action& action) {
    using Kind = app::Shell::Action::Kind;
    if (action.kind == Kind::None) return;
    const auto s = images_->stats();
    app::logf("screens: %lu drawings, %.1f ms each, slowest %.1f, copying %.1f, %lu late, slowest update %.1f; %u pictures, %u from the folder, %u failed, %.1f ms to decode",
              draws_, static_cast<double>(draw_us_) / 1000 / static_cast<double>(std::max<uint64_t>(1, draws_)),
              static_cast<double>(slowest_us_) / 1000, display_.copy_ms(), late_, static_cast<double>(slowest_update_us_) / 1000, s.loaded, s.kept, s.failed,
              s.loaded ? static_cast<double>(s.decode_us) / 1000 / s.loaded : 0.0);
    const auto memory = platform::free_memory();
    app::logf("memory: %lu MB for the application and %lu MB for the video are free", memory.application >> 20, memory.video >> 20);
    switch (action.kind) {
        case Kind::None: break;
        case Kind::AskSearch: {
            std::string text, error;
            const auto result = input::edit_text(ui::tr("Search films and series"), false, text, error, [this] { draw(); });
            if (result == input::KeyboardResult::Done) shell_->search(text);
            if (result == input::KeyboardResult::Failed) shell_->show_message(error);
            break;
        }
        case Kind::AskFilm: {
            std::string text, error;
            const auto result = input::edit_text(ui::tr("A word of the film's name, or nothing for all"), false, text, error, [this] { draw(); });
            if (result == input::KeyboardResult::Done) shell_->search_films(text);
            if (result == input::KeyboardResult::Failed) shell_->show_message(error);
            break;
        }
        case Kind::AskAddress: {
            std::string error;
            const auto result = input::edit_text(ui::tr("Address of the add-on"), false, address_, error, [this] { draw(); });
            if (result == input::KeyboardResult::Done) shell_->check_addon(address_);
            if (result == input::KeyboardResult::Failed) shell_->show_message(error);
            break;
        }
        case Kind::AskServer: {
            std::string text = settings_->now.server, error;
            const auto result = input::edit_text(ui::tr("Streaming server, like 192.168.1.5"), false, text, error, [this] { draw(); });
            if (result == input::KeyboardResult::Done) shell_->set_server(text);
            if (result == input::KeyboardResult::Failed) shell_->show_message(error);
            break;
        }
        case Kind::AskKey: {
            std::string text, error;
            const auto result = input::edit_text(ui::tr("Gemini key from aistudio.google.com, or an email for MyMemory"), true, text, error, [this] { draw(); });
            if (result == input::KeyboardResult::Done && !text.empty()) shell_->set_translation_key(text);
            if (result == input::KeyboardResult::Failed) shell_->show_message(error);
            break;
        }
        case Kind::ReadAddress: {
            std::string text;
            if (!folder_.empty()) platform::read_file(folder_ + "/addon.txt", text);
            const size_t from = text.find_first_not_of(" \r\n\t\xEF\xBB\xBF");
            if (from == std::string::npos) shell_->show_message("There is no address in " + folder_ + "/addon.txt");
            else shell_->check_addon(text.substr(from, text.find_first_of("\r\n", from) - from));
            break;
        }
        case Kind::Play: {
            if (action.stream.local) {
                struct Keeper : app::PlayerScreen::Listener {
                    app::Shell& shell;
                    const std::string& path;
                    uint64_t ms = 0, length = 0;
                    Keeper(app::Shell& s, const std::string& p) : shell(s), path(p) {}
                    void started() override {}
                    void at(uint64_t now, uint64_t length_ms, bool) override { shell.film_at(path, ms = now, length = length_ms, false); }
                    void ended(bool) override { shell.film_at(path, ms, length, true); }
                    const std::shared_ptr<const stremio::AddonSubtitles> none = std::make_shared<stremio::AddonSubtitles>();
                    std::shared_ptr<const stremio::AddonSubtitles> subtitles() override { return none; }
                } keeper(*shell_, action.stream.url);
                if (player_->play(action.stream, action.title, action.start_ms, keeper)) shell_->finished();
                break;
            }
            struct Keeper : app::PlayerScreen::Listener {
                stremio::Library& library;
                app::Shell& shell;
                const std::string& url;
                Keeper(stremio::Library& l, app::Shell& s, const std::string& u) : library(l), shell(s), url(u) {}
                void started() override { library.play_started(url); }
                void at(uint64_t ms, uint64_t length_ms, bool jumped) override {
                    library.play_at(ms, length_ms, jumped);
                    shell.playing_at(ms, length_ms);
                }
                void ended(bool failed) override { library.play_ended(failed); }
                std::shared_ptr<const stremio::AddonSubtitles> subtitles() override { return library.subtitles(); }
                std::vector<app::SourceChoice> sources() override { return shell.sources(); }
            } keeper(*service_, *shell_, action.stream.url);
            const bool seen = player_->play(action.stream, action.title, action.start_ms, keeper, {action.others, action.by_itself, action.again, action.about});
            const app::Outcome& o = player_->outcome();
            app::logf("play: %s, %lu s watched, %.1f Mbit/s, %u stalls", o.wrong ? "not the film" : o.started ? "started" : o.gave_up ? "did not start" : "left", o.watched_s, o.mbit_a_second, o.stalls);
            shell_->played(o);
            if (seen) shell_->finished();
            else if (!player_->picked().empty()) shell_->play_source(player_->picked(), o.position_ms);
            else if (player_->wants_another()) shell_->play_another(static_cast<int64_t>(o.position_ms), player_->left_by_itself());
            break;
        }
        case Kind::Tests: app::run_tests(display_, font_, pad_, http_, crash_report_); break;
        case Kind::Exit: guard_->lasted(), exit_ = true; break;
    }
    pad_.poll();  // the button that ended it is not for the shell
    redraw_ = true;
}

int App::run() {
    if (const int rc = display_.init(); rc < 0) {
        app::logf("display: %s failed 0x%08X", display_.failed_step(), static_cast<unsigned>(rc));
        return 1;
    }
    load_font(font_, font_data_, "/app0/assets/fonts/Gontserrat-Regular.ttf");
    load_font(fallback_, fallback_data_, "/app0/assets/fonts/DejaVuSans-subset.ttf");
    font_.set_fallback(&fallback_);
    if (const int rc = pad_.init(); rc < 0) app::logf("pad: init failed 0x%08X", static_cast<unsigned>(rc));
    crash_report_ = app::crash_watch();
    for (size_t at = 0; at < crash_report_.size();) {
        const size_t end = std::min(crash_report_.find('\n', at), crash_report_.size());
        app::logf("last run crashed: %s", crash_report_.substr(at, end - at).c_str());
        at = end + 1;
    }
    if (const int rc = http_.init(); rc < 0)
        app::logf("http: %s failed 0x%08X", http_.failed_step(), static_cast<unsigned>(rc));

    folder_ = data_folder();
    const std::string& folder = folder_;
    const auto in = [&](const char* sub) { return folder.empty() ? std::string() : folder + sub; };
    // Shows whether the folder outlives the application, which has to be deleted for a new version.
    std::string last_version;
    if (!folder.empty() && platform::file_size(in("/version.txt")) < 32) platform::read_file(in("/version.txt"), last_version);
    app::logf("data: '%s', last used by version '%s'", folder.c_str(), last_version.c_str());
    if (!folder.empty() && last_version != APP_VERSION && !platform::replace_file(in("/version.txt"), APP_VERSION)) app::logf("data: the version cannot be written");
    const auto log = [](const std::string& line) { app::logf("%s", line.c_str()); };
    const network::WebFactory web = [this] { return std::make_unique<network::ConsoleWeb>(http_); };
    guard_ = std::make_unique<app::StartGuard>(in("/starting"));
    if (guard_->before() > 0) app::logf("start: %d before this one did not last", guard_->before());
    if (guard_->careful()) {
        const size_t gone = app::empty_folder(in("/web")) + app::empty_folder(in("/images")) + app::empty_folder(in("/torrents"));
        app::logf("start: careful, %lu kept lists and pictures removed", static_cast<unsigned long>(gone));
    }
    settings_ = std::make_unique<app::KeptSettings>(in("/settings.json"), in("/gemini-key.txt"));
    int32_t language = -1;
    const int32_t asked = sceSystemServiceParamGetInt(ORBIS_SYSTEM_SERVICE_PARAM_ID_LANG, &language);
    app::logf("language: the console has %d (0x%08X), chosen '%s'", language, static_cast<unsigned>(asked), settings_->now.language.c_str());
    ui::set_console_arabic(asked == 0 && language == ORBIS_SYSTEM_PARAM_LANG_ARABIC);
    ui::set_language(settings_->now.language);
    player_ = std::make_unique<app::PlayerScreen>(display_, font_, pad_, http_, *settings_);
    if (!folder.empty() && platform::make_folder(folder + "/translated")) player_->keep_translations(folder + "/translated");
    if (!folder.empty() && platform::make_folder(folder + "/torrents")) player_->keep_torrents(folder + "/torrents");
    images_ = std::make_unique<ui::ImageLoader>(web, in("/images"), log);
    service_ = std::make_unique<stremio::Service>(stremio::Service::Options{web, in("/core"), in("/web"), log});
    shell_ = std::make_unique<app::Shell>(*service_, *images_, font_, *settings_, APP_VERSION);
    {
        std::vector<app::Films::Root> roots;
        for (int i = 0; i < 8; ++i) roots.push_back({"/mnt/usb" + std::to_string(i), "USB disk " + std::to_string(i + 1)});
        if (!folder.empty() && platform::make_folder(folder + "/films")) roots.push_back({folder + "/films", "This console"});
        shell_->set_films(std::make_unique<app::Films>(std::move(roots), in("/films.json"), log));
    }
    shell_->set_experience(std::make_unique<app::Experience>(in("/played.json")));
    shell_->set_taste(std::make_unique<app::Taste>(in("/taste.json")));
    if (!crash_report_.empty()) shell_->show_message("The last run ended with an error. The report is in the log.");
    if (guard_->careful()) shell_->show_message("The last starts ended early. Kept pictures and lists were removed; your account and history are still there.");
    if (folder.empty()) shell_->show_message("No folder can be written to: nothing is kept.");
    if (folder.compare(0, 6, "/data/") != 0 && !folder.empty())
        shell_->set_data_note("/data cannot be written to: what you have here may go when the application is deleted");
    platform::prepare_rust();
    service_->start();
    shell_->start();

    const uint64_t began = platform::now_us();
    uint32_t repeating = 0;
    uint64_t repeat_at = 0;
    while (!exit_) {
        pad_.poll();
        const uint64_t now = platform::now_us();
        uint32_t pressed = pad_.pressed();
        const bool fresh = pressed != 0;
        // A held direction goes on after a moment.
        if (pressed) {
            repeating = pressed;
            repeat_at = now + 400 * 1000;
        } else if (repeating && (pad_.held() & repeating) == repeating && now >= repeat_at) {
            for (const auto& b : kButtons)
                if (b.repeats) pressed |= repeating & b.bit;
            repeat_at = now + 90 * 1000;
        } else if ((pad_.held() & repeating) != repeating) {
            repeating = 0;
        }
        for (const auto& b : kButtons)
            if (pressed & b.bit) shell_->press(b.button, !fresh);

        guard_->update(now - began);
        const uint64_t start = platform::now_us();
        redraw_ |= images_->begin_frame();
        redraw_ |= shell_->update(now);
        update_us_ = platform::now_us() - start;
        slowest_update_us_ = std::max(slowest_update_us_, update_us_);
        if (redraw_) {
            redraw_ = false;
            draw();
            if (draws_ == 1) {
                sceSystemServiceHideSplashScreen();
                app::logf("ready");
            }
        } else {
            sceKernelUsleep(8000);
        }
        act(shell_->take_action());
    }
    return 0;
}

}  // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    app::log_open();
    app::logf("Stremio PS4 " APP_VERSION);
    uint64_t cores = 0;
    int32_t priority = 0;
    scePthreadGetaffinity(scePthreadSelf(), &cores);
    scePthreadGetprio(scePthreadSelf(), &priority);
    app::logf("main thread: cores 0x%lx, priority %d (new threads inherit both)", cores, priority);
    // Never destroyed: its threads may be waiting for the network.
    const int rc = (new App)->run();
    app::logf("exit %d", rc);
    // Returning from main shows a crash dialog; this closes the app normally.
    sceSystemServiceLoadExec("exit", nullptr);
    for (;;) sceKernelUsleep(1000000);
}
