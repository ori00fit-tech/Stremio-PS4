// The picture of the chosen film behind the lists: it follows the focus once that rests,
// and one picture fades into the next.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "ui/canvas.h"
#include "ui/image_loader.h"

namespace app {

class Stage {
public:
    // `url` of the picture, "" for none. True when a drawing is needed.
    bool update(const std::string& url, bool from_right, uint64_t now_us);
    // Fills the whole canvas.
    void draw(ui::Canvas& canvas, ui::Images& images);
    bool rests() const { return rests_; }  // what goes with the picture may come too
    // Gives the memory back; the picture comes again by itself.
    void release();

private:
    // Its memory stays: 8 MB at once would hold up a drawing.
    struct Picture {
        std::unique_ptr<uint32_t[]> pixels;
        bool there = false;  // otherwise only the background colour
    };
    void prepare(int width, int height);
    void fade_to(const std::string& url);  // `made_`, or nothing

    std::string wanted_, shown_;  // `shown_` is in `now_`, or fades into it
    bool from_right_ = false, rests_ = false, late_ = false, fades_ = false, changed_ = false;
    uint64_t since_us_ = 0, time_us_ = 0, fade_us_ = 0;
    // The next one is made in parts, one with every drawing: at once it would hold up the lists.
    std::shared_ptr<const ui::Image> made_from_;
    std::string made_url_;
    Picture made_;
    int made_rows_ = 0;
    Picture before_, now_;
};

}  // namespace app
