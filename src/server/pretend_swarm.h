// Stands in for a slow network of many peers, for tests: fills a PieceBuffer from a file
// in small blocks, with a limited speed, spoiled pieces and a time without any network.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>

#include "platform/threads.h"
#include "server/piece_buffer.h"

namespace server {

class PretendSwarm {
public:
    struct Manners {
        uint32_t bytes_a_second = 0;  // of all together, 0: as fast as it goes
        uint32_t delay_ms = 0;        // before the first block of a piece
        uint32_t spoil_every = 0;     // each so-manieth piece arrives broken, 0: none
    };
    PretendSwarm(PieceBuffer& buffer, player::ByteSource& file, uint32_t piece_size, Manners manners)
        : buffer_(buffer), file_(file), piece_size_(piece_size), manners_(manners) {}
    ~PretendSwarm() { stop(); }

    bool start();
    void stop();
    // Nothing comes from `after_ms` on, for `length_ms`.
    void cut(uint32_t after_ms, uint32_t length_ms);
    // Time that a peer spent without a network, up to now. 0: nobody noticed the cut.
    uint32_t held_up_ms() const { return held_up_ms_; }

private:
    static constexpr int kPeers = 5;
    void peer();
    bool hold();  // while the network is away; false: stopped
    void pace(uint32_t bytes);

    PieceBuffer& buffer_;
    player::ByteSource& file_;
    const uint32_t piece_size_;
    const Manners manners_;
    std::atomic<bool> stopped_{false};
    std::atomic<uint64_t> cut_from_us_{0}, cut_until_us_{0};
    std::atomic<uint32_t> given_{0}, held_up_ms_{0};
    platform::Mutex mutex_{"swarm"};
    uint64_t free_at_us_ = 0;  // when the line can carry the next block
    platform::Thread peers_[kPeers];
};

}  // namespace server
