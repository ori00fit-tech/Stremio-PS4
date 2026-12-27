// The other side, for tests: somebody who shares a file from this device, and a tracker
// that knows them. Both only at 127.0.0.1.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "platform/threads.h"
#include "player/byte_source.h"
#include "torrent/sha1.h"

namespace torrent {

// The description of a torrent with this one file.
std::string describe_file(player::ByteSource& file, const std::string& name, uint32_t piece_length);

class PretendSeeder {
public:
    struct Manners {
        uint32_t bytes_a_second = 0;  // 0: as fast as it goes
        uint32_t break_every = 0;     // each so-manieth block is wrong, 0: none
        uint32_t quit_after = 0;      // blocks; then it hangs up and is gone, 0: never
        uint32_t far_ms = 0;          // for how long a question and its answer travel
    };
    PretendSeeder(std::shared_ptr<player::ByteSource> file, std::string info, uint32_t piece_length, Manners manners);
    ~PretendSeeder() { stop(); }
    bool start();
    void stop();
    uint16_t port() const { return port_; }
    uint32_t blocks() const { return blocks_; }

private:
    void run();
    void serve(int socket);
    std::string part_of_description(const std::string& wish) const;
    bool send_all(int socket, const std::string& data);

    const std::shared_ptr<player::ByteSource> file_;
    const std::string info_;
    const Hash hash_;
    const uint32_t piece_length_;
    const Manners manners_;
    int listener_ = -1;
    uint16_t port_ = 0;
    std::atomic<bool> stopped_{false};
    std::atomic<uint32_t> blocks_{0};
    platform::Mutex mutex_{"seeder"};
    int client_ = -1;
    platform::Thread thread_;
};

class PretendTracker {
public:
    explicit PretendTracker(std::vector<uint16_t> ports) : ports_(std::move(ports)) {}
    ~PretendTracker() { stop(); }
    bool start();
    void stop();
    std::string address() const { return "udp://127.0.0.1:" + std::to_string(port_) + "/announce"; }
    uint32_t asked() const { return asked_; }

private:
    void run();
    const std::vector<uint16_t> ports_;
    int socket_ = -1;
    uint16_t port_ = 0;
    std::atomic<bool> stopped_{false};
    std::atomic<uint32_t> asked_{0};
    platform::Thread thread_;
};

}  // namespace torrent
