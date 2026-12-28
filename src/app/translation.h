// English subtitles into Arabic, by a service on the internet that sees nothing but their
// lines. Asks for what is about to be shown, so a film that is left costs little.
// Platform independent; whoever uses it carries the requests.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "network/web.h"
#include "player/subtitles.h"

namespace app {

class Translation {
public:
    // MyMemory needs no key but takes about this much from one address in a day.
    static constexpr size_t kMostWithoutKey = 5000;

    static constexpr size_t kMostWithEmail = 50000;

    // With a key Google's Gemini translates, else MyMemory. An email address in place of the
    // key goes to MyMemory, which takes more then.
    Translation(std::vector<player::Cue> cues, std::string key);
    static bool is_email(const std::string& key) { return key.find('@') != std::string::npos; }
    bool too_long() const { return key_.empty() && letters_ > (email_.empty() ? kMostWithoutKey : kMostWithEmail); }

    struct Request {
        std::string method, url, body;
        std::string header, value;  // the key: never in the address, which may get into a log
        std::vector<size_t> lines;
    };
    // What to ask for while `position_us` is shown. False: nothing for now.
    bool next(int64_t position_us, Request& out) const;
    // Seconds to wait before the next request.
    int take(const Request& request, const network::Reply& reply);

    // With the lines in Arabic that are there; the others stay as they were.
    const std::vector<player::Cue>& cues() const { return cues_; }
    size_t translated() const { return translated_; }
    bool finished() const { return open_ == 0 || !problem_.empty(); }
    // Why no more lines will come, for the user; "" for none.
    const std::string& problem() const { return problem_; }
    size_t letters() const { return letters_; }

    // For the next time. `load` refuses what was made from other lines.
    std::string save() const;
    bool load(const std::string& saved);

private:
    enum class State : uint8_t { Open, Done, Left };  // Left: the service does not take it
    struct Line {
        std::string english, arabic;
        State state = State::Open;
    };
    void set(size_t line, const std::string& arabic);
    void leave(size_t line);
    std::map<size_t, std::string> read(const Request& request, const std::string& body) const;

    std::vector<player::Cue> cues_;
    std::vector<Line> lines_;  // one for each cue
    std::string key_, email_, problem_;
    size_t open_ = 0, translated_ = 0, letters_ = 0;
    size_t batch_;
    int failures_ = 0;    // in a row
    bool other_model_ = false;
};

}  // namespace app
