// The real screens with the real stremio-core and the real network, on a computer.
// Usage: simulator <folder for data and pictures> <step>...
//   up down left right cross circle triangle square l1 r1 options   press a button
//   search=<text>   what the console's keyboard would return
//   addon=<address>   the same for the address of an add-on
//   wait            until nothing has changed for a second, at most 20
//   watch=<min>/<min>   what the player would tell of the stream chosen last: where it
//                   was left, and how long it is
//   shot=<name>     write <folder>/<name>.ppm
//   pause=<ms>      goes on drawing that long
//   streams         until the open title has its streams
//   time            how long the screen takes to draw
//   soak=<seconds>  any buttons in any order, and whether the memory grows
// ARABIC=1: a console whose language is Arabic.
// REPLAY=<folder> keeps every answer there and asks the network only once for each.
// With it, BAD=<percent> of the requests fail and SLOW=<ms> is the longest answer.
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

#include "app/shell.h"
#include "network/disk_cache.h"
#include "platform/files.h"
#include "stremio/service.h"
#include "ui/image_loader.h"
#include "ui/words.h"

namespace {

// Runs curl, without a shell in between.
class CurlWeb : public network::Web {
public:
    network::Reply request(const std::string& method, const std::string& url, const std::string& body,
                           size_t max_bytes) override {
        network::Reply reply;
        int out[2];
        if (pipe(out) != 0) return reply;
        const std::string limit = std::to_string(max_bytes);
        const pid_t child = fork();
        if (child == 0) {
            dup2(out[1], 1);
            close(out[0]);
            close(out[1]);
            if (method == "GET")
                execlp("curl", "curl", "-sSL", "--proto-redir", "=https", "--max-time", "20", "--max-filesize", limit.c_str(),
                       "-w", "%{http_code}", "--url", url.c_str(), nullptr);
            else
                execlp("curl", "curl", "-sSL", "-X", method.c_str(), "-H", "Content-Type: application/json", "--data-raw",
                       body.c_str(), "--max-time", "20", "-w", "%{http_code}", "--url", url.c_str(), nullptr);
            _exit(127);
        }
        close(out[1]);
        char chunk[65536];
        for (ssize_t n; (n = read(out[0], chunk, sizeof chunk)) > 0;) reply.body.append(chunk, static_cast<size_t>(n));
        close(out[0]);
        int status = 0;
        waitpid(child, &status, 0);
        if (reply.body.size() >= 3) {
            reply.status = std::atoi(reply.body.c_str() + reply.body.size() - 3);
            reply.body.resize(reply.body.size() - 3);
        }
        if (reply.status == 0) reply.error = "curl ended with " + std::to_string(WEXITSTATUS(status));
        return reply;
    }
};

int setting(const char* name) {
    const char* value = std::getenv(name);
    return value ? std::atoi(value) : 0;
}

// A bad network that is the same every time, without troubling real servers.
class ReplayWeb : public network::Web {
public:
    explicit ReplayWeb(const std::string& folder) : answers_(folder, 1u << 20) {}
    network::Reply request(const std::string& method, const std::string& url, const std::string& body,
                           size_t max_bytes) override {
        static std::atomic<int> asked{0};
        network::Reply reply;
        const int slow = setting("SLOW");
        if (slow > 0) platform::sleep_us(static_cast<uint32_t>(std::rand() % slow) * 1000);
        reply.error = "replay: failed";
        if (std::rand() % 100 < setting("BAD") || network::is_private(url) || method != "GET") return reply;
        int64_t status = 0;
        if (!answers_.load(url, reply.body, status)) {
            if (++asked > 400) return reply;
            reply = web_.request(method, url, body, max_bytes);
            status = reply.status;
            if (status != 0) answers_.store(url, reply.body, status);
        }
        reply.status = static_cast<int>(status);
        return reply;
    }

private:
    CurlWeb web_;
    const network::DiskCache answers_;
};

long memory_kb() {
    std::ifstream file("/proc/self/statm");
    long all = 0, resident = 0;
    file >> all >> resident;
    return resident * 4;
}

std::vector<uint8_t> read_all(const char* path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    const std::string folder = argv[1];
    for (const char* sub : {"", "/core", "/web", "/images"}) mkdir((folder + sub).c_str(), 0755);
    const auto latin = read_all(SOURCE_DIR "/assets/fonts/Gontserrat-Regular.ttf");
    const auto wide = read_all(SOURCE_DIR "/assets/fonts/DejaVuSans-subset.ttf");
    ui::Font font, fallback;
    if (!font.load(latin) || !fallback.load(wide)) return 1;
    font.set_fallback(&fallback);

    const char* const replay = std::getenv("REPLAY");
    if (replay) mkdir(replay, 0755);
    const network::WebFactory web = [replay]() -> std::unique_ptr<network::Web> {
        if (replay) return std::make_unique<ReplayWeb>(replay);
        return std::make_unique<CurlWeb>();
    };
    const uint64_t began = platform::now_us();
    const auto log = [began](const std::string& line) {
        std::fprintf(stderr, "%6lu %s\n", static_cast<unsigned long>((platform::now_us() - began) / 1000), line.c_str());
    };
    stremio::Service service({web, folder + "/core", folder + "/web", log});
    service.start();
    ui::ImageLoader images(web, folder + "/images", log);
    app::KeptSettings settings(folder + "/settings.json");
    ui::set_console_arabic(std::getenv("ARABIC") != nullptr);
    ui::set_language(settings.now.language);
    app::Shell shell(service, images, font, settings, "simulator");
    if (const char* const films = std::getenv("FILMS"))  // a folder in place of a disk
        shell.set_films(std::make_unique<app::Films>(std::vector<app::Films::Root>{{films, "USB disk 1"}}, folder + "/films.json", log));
    shell.set_experience(std::make_unique<app::Experience>(folder + "/played.json"));
    shell.set_taste(std::make_unique<app::Taste>(folder + "/taste.json"));
    shell.start();

    constexpr int kW = 1920, kH = 1080;
    std::vector<uint32_t> pixels(kW * kH);
    ui::Canvas canvas(pixels.data(), kW, kH, kW);
    uint64_t draws = 0, draw_us = 0, slowest_us = 0, slowest_update_us = 0;
    const auto frame = [&] {
        const uint64_t before = platform::now_us();
        const bool arrived = images.begin_frame();
        const bool changed = shell.update(before);
        slowest_update_us = std::max(slowest_update_us, platform::now_us() - before);
        if (!arrived && !changed) return false;
        const uint64_t start = platform::now_us();
        shell.draw(canvas);
        const uint64_t took = platform::now_us() - start;
        draw_us += took;
        slowest_us = std::max(slowest_us, took);
        ++draws;
        return true;
    };
    const std::pair<const char*, app::Button> buttons[] = {
        {"up", app::Button::Up}, {"down", app::Button::Down}, {"left", app::Button::Left}, {"right", app::Button::Right},
        {"cross", app::Button::Cross}, {"circle", app::Button::Circle}, {"triangle", app::Button::Triangle},
        {"square", app::Button::Square}, {"l1", app::Button::L1}, {"r1", app::Button::R1}, {"options", app::Button::Options}};
    std::string playing;
    uint64_t playing_from = 0;
    for (int i = 2; i < argc; ++i) {
        const std::string step = argv[i];
        for (const auto& [name, button] : buttons)
            if (step == name) shell.press(button);
        if (step.compare(0, 7, "search=") == 0) shell.search(step.substr(7));
        if (step.compare(0, 6, "addon=") == 0) shell.check_addon(step.substr(6));
        unsigned at = 0, length = 0;
        if (std::sscanf(step.c_str(), "watch=%u/%u", &at, &length) == 2) {
            service.play_started(playing);
            // What the add-ons have for it, as the player's menu gets it.
            for (int n = 0; n < 100 && (service.subtitles()->url != playing || service.subtitles()->loading || service.subtitles()->files.empty()); ++n)
                usleep(100 * 1000);
            const auto subtitles = service.subtitles();
            std::printf("SUBTITLES %zu, first '%s' from %s\n", subtitles->files.size(),
                        subtitles->files.empty() ? "" : subtitles->files[0].language.c_str(),
                        subtitles->files.empty() ? "" : subtitles->files[0].addon.c_str());
            for (uint64_t ms = playing_from; ms < at * 60000ull; ms += 60000) service.play_at(ms, length * 60000ull, false);
            service.play_at(at * 60000ull, length * 60000ull, false);
            shell.playing_at(at * 60000ull, length * 60000ull);
            service.play_ended(false);
            app::Outcome outcome;
            outcome.started = true;
            shell.played(outcome);
        }
        if (step == "time") {
            const uint64_t start = platform::now_us();
            for (int n = 0; n < 100; ++n) shell.draw(canvas);
            std::printf("TIME %.2f ms\n", static_cast<double>(platform::now_us() - start) / 100000);
        }
        unsigned ms = 0;
        if (std::sscanf(step.c_str(), "pause=%u", &ms) == 1)
            for (const uint64_t end = platform::now_us() + ms * 1000ull; platform::now_us() < end; usleep(8000)) frame();
        if (step == "streams") {
            const uint64_t start = platform::now_us();
            const auto there = [&] {
                const auto d = service.details();
                return std::any_of(d->streams.begin(), d->streams.end(), [](const auto& s) { return !s.url.empty(); });
            };
            while (!there() && platform::now_us() - start < 30000000) {
                frame();
                usleep(8000);
            }
            std::printf("STREAMS after %lu ms\n", static_cast<unsigned long>((platform::now_us() - start) / 1000));
        }
        unsigned seconds = 0;
        if (std::sscanf(step.c_str(), "soak=%u", &seconds) == 1) {
            const uint64_t end = platform::now_us() + seconds * 1000000ull;
            uint64_t told = 0;
            unsigned long pressed = 0;
            while (platform::now_us() < end) {
                if (std::rand() % 4 == 0) {
                    // Mostly moving around, as people do.
                    const size_t n = std::rand() % 3 ? static_cast<size_t>(std::rand() % 4) : static_cast<size_t>(std::rand()) % std::size(buttons);
                    shell.press(buttons[n].second);
                    ++pressed;
                }
                frame();
                usleep(4000);
                const auto action = shell.take_action();
                if (action.kind == app::Shell::Action::Kind::AskSearch) shell.search(std::rand() % 2 ? "sintel" : "\u0641\u064a\u0644\u0645");
                if (action.kind == app::Shell::Action::Kind::AskFilm) shell.search_films(std::rand() % 2 ? "" : "e1");
                if (action.kind == app::Shell::Action::Kind::Play && action.stream.local) {
                    const uint64_t to = static_cast<uint64_t>(std::rand() % 1000) * 1000;
                    shell.film_at(action.stream.url, to, 1000000, true);
                    if (to > 950000) shell.finished();
                } else if (action.kind == app::Shell::Action::Kind::Play) {
                    app::Outcome outcome;
                    outcome.started = std::rand() % 3 != 0, outcome.gave_up = !outcome.started, outcome.watched_s = 1200, outcome.mbit_a_second = std::rand() % 20;
                    outcome.stalls = static_cast<uint32_t>(std::rand() % 12), outcome.shown = 28000;
                    shell.played(outcome);
                    service.play_started(action.stream.url);
                    for (uint64_t ms = 0; ms < 600000; ms += 60000) service.play_at(ms, 700000, false);
                    service.play_ended(std::rand() % 4 == 0);
                }
                if (platform::now_us() - told > 5000000) {
                    told = platform::now_us();
                    std::printf("SOAK %lu buttons, %ld MB\n", pressed, memory_kb() / 1024);
                    std::fflush(stdout);
                }
            }
        }
        if (step == "wait") {
            int quiet = 0;
            for (int n = 0; n < 1250 && quiet < 62; ++n) {
                quiet = frame() ? 0 : quiet + 1;
                usleep(16000);
            }
        }
        frame();
        if (step.compare(0, 5, "shot=") == 0) {
            shell.draw(canvas);
            std::ofstream out(folder + "/" + step.substr(5) + ".ppm", std::ios::binary);
            out << "P6\n" << kW << ' ' << kH << "\n255\n";
            std::string row(kW * 3, '\0');
            for (int y = 0; y < kH; ++y) {
                for (int x = 0; x < kW; ++x)
                    for (int k = 0; k < 3; ++k) row[static_cast<size_t>(x * 3 + k)] = static_cast<char>(canvas.row(y)[x] >> (16 - 8 * k));
                out << row;
            }
        }
        const auto action = shell.take_action();
        using Kind = app::Shell::Action::Kind;
        if (action.kind == Kind::Play) {
            playing = action.stream.url;
            playing_from = action.start_ms;
            std::printf("PLAY '%s' %s, %zu subtitles, from %lu ms on\n", action.title.c_str(), playing.c_str(),
                        action.stream.subtitles.size(), static_cast<unsigned long>(playing_from));
        }
        if (action.kind == Kind::AskSearch || action.kind == Kind::AskFilm) std::puts("KEYBOARD");
        if (step.compare(0, 6, "films=") == 0) shell.search_films(step.substr(6));
        if (action.kind == Kind::Tests) std::puts("TESTS");
        if (action.kind == Kind::Exit) std::puts("EXIT");
    }
    const auto s = images.stats();
    std::printf("%lu drawings, %.1f ms each, slowest %.1f ms, slowest update %.1f ms; %u pictures, %u from the folder, %u failed, %.1f ms to decode\n",
                static_cast<unsigned long>(draws), static_cast<double>(draw_us) / 1000 / static_cast<double>(std::max<uint64_t>(1, draws)),
                static_cast<double>(slowest_us) / 1000, static_cast<double>(slowest_update_us) / 1000, s.loaded, s.kept, s.failed,
                s.loaded ? static_cast<double>(s.decode_us) / 1000 / s.loaded : 0.0);
}
