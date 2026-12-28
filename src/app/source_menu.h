// The choice of another source over a playing film, to go on there at the same place. Has
// the place and size of SubtitleMenu. Platform independent.
#pragma once

#include <string>
#include <vector>

#include "app/button.h"
#include "ui/canvas.h"

namespace app {

// One that can be played, in the words of the page of the title.
struct SourceChoice {
    std::string url;
    std::string name, addon, facts;
    std::string tested;      // how it did here before, "" for nothing
    bool did_well = false;   // then
    bool suggested = false;  // in place of the one that plays
};

class SourceMenu {
public:
    // `playing`: address of the one that is seen. `leave`: it does badly, the suggested one
    // is offered first.
    void open(std::vector<SourceChoice> all, const std::string& playing, bool leave);
    bool is_open() const { return open_; }
    void close() { open_ = false; }

    // True: chosen() is wanted now.
    bool press(Button button);
    const std::string& chosen() const { return all_[static_cast<size_t>(at_)].url; }

    void draw(ui::Canvas& canvas, const ui::Font& font) const;

private:
    std::vector<SourceChoice> all_;
    std::string playing_;
    bool open_ = false;
    int at_ = 0;
};

}  // namespace app
