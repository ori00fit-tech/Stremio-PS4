// Lets the player read a file of the console, for tests without a network. Network
// streams never get this one: a playlist must not lead to local files.
#pragma once

#include <orbis/libkernel.h>

#include "player/video_player.h"

namespace player {

class LocalIo : public MediaIo {
public:
    std::unique_ptr<ByteSource> open(const std::string& path) override;
    void cancel() override {}
};

}  // namespace player
