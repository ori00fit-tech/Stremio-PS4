// Opens the addresses of a stream over HTTPS for the player's engine.
#pragma once

#include <orbis/libkernel.h>

#include <atomic>
#include <memory>
#include <string>

#include "network/http_ps4.h"
#include "network/remote_file_ps4.h"
#include "player/video_player.h"

namespace network {

// A plain file is read in ranges, ahead of the player. The parts of an HLS stream
// are small and fetched whole, which also works with servers without ranges.
class NetworkIo : public player::MediaIo {
public:
    struct Stats {
        uint32_t requests = 0, failures = 0;
        uint64_t bytes = 0;
        uint32_t busy_ms = 0, slowest_ms = 0;
    };

    explicit NetworkIo(HttpClient& client);
    ~NetworkIo() override;

    std::unique_ptr<player::ByteSource> open(const std::string& address) override;
    void cancel() override;

    Stats stats() const;
    // The last failure. Read it once the player is closed.
    const HttpResult& last_error() const { return error_; }

private:
    std::unique_ptr<player::ByteSource> open_part(const std::string& address);

    HttpClient& client_;
    std::atomic<bool> cancelled_{false};
    std::atomic<int> request_{-1};
    mutable OrbisPthreadMutex mutex_ = {};  // guards what follows
    std::shared_ptr<RemoteFile> file_;
    Stats stats_;
    HttpResult error_;
};

}  // namespace network
