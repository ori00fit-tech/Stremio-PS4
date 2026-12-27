// Opens the addresses of a stream over HTTPS for the player's engine.
#pragma once

#include <orbis/libkernel.h>

#include <atomic>
#include <memory>
#include <string>
#include <vector>

#include "network/http_ps4.h"
#include "network/remote_file_ps4.h"
#include "player/video_player.h"

namespace network {

// Playlists and what servers without ranges send are fetched whole, everything else in ranges over several connections.
// The parts of an HLS stream also work with servers without ranges.
constexpr size_t kMaxPart = 64 * 1024 * 1024;
// HttpResult::step when the address leads to a page.
inline constexpr const char* kPageStep = "a page, not a film";

class NetworkIo : public player::MediaIo {
public:
    struct Stats {
        uint32_t requests = 0, failures = 0;
        uint64_t bytes = 0;
        uint32_t slowest_ms = 0;
    };

    // `home`: "http://host:port" of the streaming server of the user, when the film comes
    // from there. Nothing else is opened without encryption.
    explicit NetworkIo(HttpClient& client, std::string home = "");
    ~NetworkIo() override;

    std::unique_ptr<player::ByteSource> open(const std::string& address) override;
    void cancel() override;

    Stats stats() const;
    // The film waits for a server that wants fewer requests.
    bool server_busy() const;
    // The last failure. Read it once the player is closed.
    HttpResult last_error() const;

private:
    std::unique_ptr<player::ByteSource> open_whole(const std::string& address, size_t most = kMaxPart);
    std::unique_ptr<player::ByteSource> open_small(const std::string& address);
    std::unique_ptr<player::ByteSource> open_ranges(const std::string& address);
    void collect_closed();
    bool allowed(const std::string& address) const;

    HttpClient& client_;
    const std::string home_;
    ConnectionPool pool_;
    std::vector<std::string> playlists_;  // whose addresses do not tell; the same thread
    bool playlist_ = false, no_ranges_ = false, worked_ = false;  // only the player's thread
    Canceller canceller_;
    std::atomic<bool> playlist_busy_{false};
    mutable OrbisPthreadMutex mutex_ = {};  // guards what follows
    std::vector<std::shared_ptr<RemoteFile>> files_;  // in use by the player
    Stats stats_;
    HttpResult error_;
};

}  // namespace network
