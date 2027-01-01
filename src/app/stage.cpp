#include "app/stage.h"

#include <algorithm>

#include "platform/crew.h"
#include "ui/theme.h"

namespace app {
namespace {
constexpr uint64_t kRestUs = 350 * 1000;   // no pictures are fetched for what is only passed
constexpr uint64_t kLateUs = 1200 * 1000;  // then the one of another film goes
constexpr uint64_t kFadeUs = 260 * 1000;
constexpr int kRowsAtOnce = 120;  // more would come late on the console
}  // namespace

bool Stage::update(const std::string& url, bool from_right, uint64_t now) {
    time_us_ = now;
    if (url != wanted_ || from_right != from_right_) {
        if (from_right != from_right_) release();
        wanted_ = url;
        from_right_ = from_right;
        since_us_ = now;
        rests_ = late_ = false;
    }
    bool draw = changed_;
    changed_ = false;
    if (!rests_ && now - since_us_ >= kRestUs) draw = rests_ = true;
    if (!late_ && now - since_us_ >= kLateUs) late_ = true, draw |= shown_ != wanted_;
    if (fades_) {
        draw = true;
        if (now - fade_us_ >= kFadeUs) {
            fades_ = false;
            before_.there = false;
        }
    }
    return draw;
}

void Stage::release() {
    before_ = {};
    now_ = {};
    made_ = {};
    made_from_.reset();
    shown_.clear();
    fades_ = false;
    changed_ = true;
}

// Dark where the words are, once for all drawings.
void Stage::prepare(int width, int height) {
    platform::share(kRowsAtOnce, [&](int from, int to) {
        ui::Canvas c(made_.pixels.get(), width, height, width);
        c.clip(0, made_rows_ + from, width, to - from);
        if (from_right_) c.mirror(0, width);
        c.image(0, 0, *made_from_);
        c.shade(0, 0, width * 9 / 10, height, ui::kBackground, 235, 0, true);
        c.shade(0, 0, width, height / 2, ui::kBackground, 70, 90);
        c.shade(0, height / 2, width, height - height / 2, ui::kBackground, 90, 245);
    });
    made_rows_ += kRowsAtOnce;
    changed_ = true;
    if (made_rows_ < height) return;
    made_from_.reset();
    made_.there = true;
    fade_to(made_url_);
}

void Stage::fade_to(const std::string& url) {
    std::swap(before_, now_);
    std::swap(now_, made_);
    made_.there = false;
    shown_ = url;
    fades_ = changed_ = true;
    fade_us_ = time_us_;
}

void Stage::draw(ui::Canvas& c, ui::Images& images) {
    if (made_from_ && made_url_ != wanted_) made_from_.reset();
    if (made_from_) {
        prepare(c.width(), c.height());
    } else if (rests_ && !fades_ && shown_ != wanted_) {
        auto image = images.get(wanted_, c.width(), c.height());
        if (image && image->width == c.width() && image->height == c.height()) {
            made_from_ = std::move(image);
            made_url_ = wanted_;
            if (!made_.pixels) made_.pixels.reset(new uint32_t[static_cast<size_t>(c.width()) * static_cast<size_t>(c.height())]);  // not cleared, that takes long
            made_rows_ = 0;
            changed_ = true;
        } else if ((late_ || wanted_.empty()) && now_.there) {
            fade_to("");
        }
    }
    const uint32_t part = fades_ ? static_cast<uint32_t>(std::min<uint64_t>(256, (time_us_ - fade_us_) * 256 / kFadeUs)) : 256;
    const size_t w = static_cast<size_t>(c.width());
    if (part >= 256 || (!before_.there && !now_.there)) {
        if (!now_.there) return c.rect(0, 0, c.width(), c.height(), ui::kBackground);
        return platform::share(c.height(), [&](int from, int to) {
            for (int y = from; y < to; ++y) std::copy_n(&now_.pixels[static_cast<size_t>(y) * w], w, c.row(y));
        });
    }
    const std::vector<uint32_t> plain(w, ui::kBackground);
    platform::share(c.height(), [&](int from, int to) {
        for (int y = from; y < to; ++y) {
            const size_t at = static_cast<size_t>(y) * w;
            ui::mix_row(c.row(y), before_.there ? &before_.pixels[at] : plain.data(), now_.there ? &now_.pixels[at] : plain.data(), c.width(), part);
        }
    });
}

}  // namespace app
