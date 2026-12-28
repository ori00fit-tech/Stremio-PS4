#include "app/stage.h"

#include <algorithm>

#include "ui/theme.h"

namespace app {
namespace {
constexpr uint64_t kRestUs = 350 * 1000;   // no pictures are fetched for what is only passed
constexpr uint64_t kLateUs = 1200 * 1000;  // then the one of another film goes
constexpr uint64_t kFadeUs = 260 * 1000;
constexpr int kRowsAtOnce = 90;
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
            before_ = {};
        }
    }
    return draw;
}

void Stage::release() {
    before_ = {};
    now_ = made_ = {};
    made_from_.reset();
    shown_.clear();
    fades_ = false;
    changed_ = true;
}

// Dark where the words are, once for all drawings.
void Stage::prepare(int width, int height) {
    ui::Canvas c(made_.data(), width, height, width);
    c.clip(0, made_rows_, width, kRowsAtOnce);
    made_rows_ += kRowsAtOnce;
    if (from_right_) c.mirror(0, width);
    c.image(0, 0, *made_from_);
    c.shade(0, 0, width * 9 / 10, height, ui::kBackground, 235, 0, true);
    c.shade(0, 0, width, height / 2, ui::kBackground, 70, 90);
    c.shade(0, height / 2, width, height - height / 2, ui::kBackground, 90, 245);
    changed_ = true;
    if (made_rows_ < height) return;
    made_from_.reset();
    fade_to(std::move(made_), made_url_);
    made_ = {};
}

void Stage::fade_to(std::vector<uint32_t> next, const std::string& url) {
    before_ = std::move(now_);
    now_ = std::move(next);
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
            made_.resize(static_cast<size_t>(c.width()) * c.height());
            made_rows_ = 0;
            changed_ = true;
        } else if ((late_ || wanted_.empty()) && !now_.empty()) {
            fade_to({}, "");
        }
    }
    const uint32_t part = fades_ ? static_cast<uint32_t>(std::min<uint64_t>(256, (time_us_ - fade_us_) * 256 / kFadeUs)) : 256;
    const size_t w = static_cast<size_t>(c.width());
    if (part >= 256 || (before_.empty() && now_.empty())) {
        if (now_.empty()) return c.rect(0, 0, c.width(), c.height(), ui::kBackground);
        for (int y = 0; y < c.height(); ++y) std::copy_n(&now_[static_cast<size_t>(y) * w], w, c.row(y));
        return;
    }
    const std::vector<uint32_t> plain(w, ui::kBackground);
    const uint32_t rest = 256 - part;
    for (int y = 0; y < c.height(); ++y) {
        const uint32_t* const a = before_.empty() ? plain.data() : &before_[static_cast<size_t>(y) * w];
        const uint32_t* const b = now_.empty() ? plain.data() : &now_[static_cast<size_t>(y) * w];
        uint32_t* const out = c.row(y);
        for (size_t x = 0; x < w; ++x) {
            const uint32_t rb = ((a[x] & 0xFF00FF) * rest + (b[x] & 0xFF00FF) * part) >> 8 & 0xFF00FF;
            const uint32_t g = ((a[x] & 0x00FF00) * rest + (b[x] & 0x00FF00) * part) >> 8 & 0x00FF00;
            out[x] = 0xFF000000u | rb | g;
        }
    }
}

}  // namespace app
