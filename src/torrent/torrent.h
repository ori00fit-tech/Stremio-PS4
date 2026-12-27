// Gets one film out of a torrent while it is watched: only the pieces around the place
// where it is read, into memory of a fixed size. Nothing is written to the disk and
// nothing is sent to others. BitTorrent v1 over TCP; peers come from trackers and from
// other peers. One thread speaks with all of them.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "platform/threads.h"
#include "player/video_player.h"
#include "server/piece_buffer.h"
#include "torrent/metadata.h"
#include "torrent/trackers.h"

namespace torrent {

struct Source {
    Hash hash = {};
    int file = -1;  // -1: the largest film
    std::vector<std::string> trackers;
};

struct Options {
    uint64_t memory = 64 * 1024 * 1024;  // for the film
    uint64_t most_memory = 0;            // when its pieces are so large that `memory` holds only a few
    int connections = 40;
    uint32_t give_up_ms = 90 * 1000;     // when nobody has described the torrent until then
    bool allow_local = false;            // peers in the own network and on this device
    FetcherFactory fetchers;             // for trackers on the web; none: only UDP
};

enum class State { Idle, Searching, Ready, Failed };

struct Stats {
    State state = State::Idle;
    int trackers = 0, answered = 0;                 // that were asked, that gave an answer
    int known = 0, connected = 0, giving = 0;       // peers
    uint64_t received = 0, wasted = 0;              // bytes of the film; of these, for nothing
    double bytes_a_second = 0;
    uint32_t silent_ms = 0;                         // since any of those who were asked said anything
    uint32_t spoiled = 0;                           // pieces with a wrong checksum
    uint32_t piece_length = 0;
    uint32_t longest_loop_ms = 0;                   // of the thread
    server::PieceBuffer::Stats pieces;
};

class Torrent {
public:
    explicit Torrent(Options options) : options_(std::move(options)) {}
    ~Torrent() { stop(); }

    bool start(const Source& source);
    // May take some seconds while a name is being looked up.
    void stop();
    // The same without waiting: gives the memory back and tells everything to end. Then
    // the object is to be kept until it is over().
    void leave();
    bool over() const { return trackers_.over(); }
    void add_peers(const std::vector<Address>& peers);

    State state() const { return state_; }
    std::string error() const;  // for people, once it is Failed
    Stats stats() const;
    // Once it is Ready.
    std::shared_ptr<player::ByteSource> film() const;
    std::string file_name() const;

private:
    static constexpr uint32_t kBlock = 16 * 1024;
    struct Request {
        uint64_t piece;
        uint32_t block, size;
        uint64_t at_us;
    };
    struct Peer {
        int socket = -1;
        uint64_t key = 0;
        enum class Phase { Connecting, Greeting, Open } phase = Phase::Connecting;
        std::string in, out, pieces;  // pieces: one bit each
        size_t used = 0;              // of `in`
        bool choked = true, interested = false, described = false;  // described: asked for the metadata
        int metadata_id = 0;
        uint32_t metadata_size = 0;
        std::vector<Request> requests;
        uint64_t since_us = 0, heard_us = 0, sent_us = 0, gave_us = 0, asked_metadata_us = 0;
        uint64_t received = 0;
        // Its speed while something was asked of it; idle time says nothing.
        double busy_us = 0, busy_bytes = 0, rate = 0;
        bool liar = false, lost = false;  // lost: has not said a word for long
        bool slow = false;  // let requests wait too long
    };
    struct Known {
        int failures = 0;
        uint64_t next_us = 0;
        bool connected = false, banned = false;
    };
    // A piece on its way.
    struct Active {
        server::PieceBuffer::Job job;
        std::vector<uint8_t> done, asked;  // for each block; asked: by how many
        std::vector<uint64_t> givers;      // peers, of each block
        uint32_t left = 0;
        bool urgent = false;
        double rate = 0, best = 0;         // of those who have it: together, and of the quickest
        Sha1 sum;                          // of the first `summed` blocks
        uint32_t summed = 0;
        uint64_t order = 0;                // of the buffer: smaller is needed sooner
        bool preferred = false;            // others have made room for it
    };

    void run();
    void admit(uint64_t now);
    bool pump(Peer& peer, uint64_t now, bool& busy);  // false: it has to go
    bool flush(Peer& peer, uint64_t now);
    bool understand(Peer& peer, uint64_t now);        // false: it makes no sense
    bool message(Peer& peer, const char* data, size_t size, uint64_t now);
    bool extended(Peer& peer, const char* data, size_t size, uint64_t now);
    bool block(Peer& peer, uint64_t piece, uint32_t begin, const char* data, size_t size, uint64_t now);
    // Checksums are made in small portions: a large piece at once would stop everything.
    bool check_pieces();
    void complete(Active& active);
    double speed(const Peer& peer) const { return peer.received ? std::max(peer.rate, 100.0) : usual_rate_; }
    double seconds_for(const Peer& peer, size_t blocks) const { return static_cast<double>(blocks) * kBlock / speed(peer); }
    void measure(Active& active) const;
    void add(const server::PieceBuffer::Job& job);
    void ask(Peer& peer, Active& active, uint32_t block, uint64_t now);
    void help_urgent(uint64_t now);
    void prefer(Active& active);
    void sort_active();
    void take_sooner();
    void ban(uint64_t peer);
    void ask_metadata(Peer& peer, uint64_t now);
    void metadata_arrived();
    void ask_blocks(Peer& peer, uint64_t now);
    void release(Peer& peer, const Request& request);
    void release_all(Peer& peer);
    void close(Peer& peer, bool failed, uint64_t now);
    void manage(uint64_t now);
    static bool has(const Peer& peer, uint64_t piece);
    Active* active(uint64_t piece);
    void fail(const std::string& why);

    const Options options_;
    Source source_;
    std::string peer_id_;
    std::atomic<State> state_{State::Idle};
    std::atomic<bool> stopped_{false};
    Trackers trackers_;

    // Only the thread, except before start().
    std::list<Peer> peers_;
    std::map<uint64_t, Known> known_;
    std::list<Active> active_;
    // Of pieces that arrived broken: who gave each block, and its checksum. The right piece
    // then tells who lied.
    struct Suspects {
        std::vector<uint64_t> givers, sums;
    };
    std::multimap<uint64_t, Suspects> suspects_;
    double usual_rate_ = 50000;  // of one peer, for those who have not given anything yet
    std::string metadata_;
    std::vector<uint8_t> metadata_done_;
    std::vector<uint64_t> metadata_givers_;
    uint64_t started_us_ = 0, managed_us_ = 0, received_ = 0, counted_ = 0;
    double all_rate_ = 0;
    Info info_;

    mutable platform::Mutex mutex_{"torrent"};  // guards what follows
    std::vector<Address> fresh_;
    std::shared_ptr<server::PieceBuffer> buffer_;
    std::shared_ptr<player::ByteSource> film_;
    std::string error_, file_name_;
    Stats stats_;
    platform::Thread thread_;
};

// Opens a torrent for the player: waits until it is known what is in it.
class TorrentIo : public player::MediaIo {
public:
    explicit TorrentIo(Torrent& torrent) : torrent_(torrent) {}
    std::unique_ptr<player::ByteSource> open(const std::string& address) override;
    void cancel() override;

private:
    Torrent& torrent_;
    std::atomic<bool> cancelled_{false};
};

}  // namespace torrent
