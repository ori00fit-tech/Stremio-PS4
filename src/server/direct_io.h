// Lets the player read a film of this application without a server in between. On a slow
// line that halves the wait after a jump: the requests of an HTTP client, several at a
// time, compete for it. It also needs no second memory for the same bytes.
#pragma once

#include <memory>
#include <string>
#include <utility>

#include "player/video_player.h"

namespace server {

class DirectIo : public player::MediaIo {
public:
    explicit DirectIo(std::shared_ptr<player::ByteSource> film) : film_(std::move(film)) {}
    // Only this one film, whatever the address.
    std::unique_ptr<player::ByteSource> open(const std::string&) override { return std::make_unique<Reader>(film_); }
    void cancel() override { film_->cancel(); }

private:
    struct Reader : player::ByteSource {
        explicit Reader(std::shared_ptr<player::ByteSource> f) : film(std::move(f)) {}
        uint64_t size() const override { return film->size(); }
        int32_t read(uint64_t position, uint8_t* out, uint32_t size) override { return film->read(position, out, size); }
        void cancel() override { film->cancel(); }
        const std::shared_ptr<player::ByteSource> film;
    };
    const std::shared_ptr<player::ByteSource> film_;
};

}  // namespace server
