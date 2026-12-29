#include "torrent/torrent.h"

#include <algorithm>
#include <cstring>
#include <random>

#include "server/direct_io.h"
#include "server/socket.h"

namespace torrent {
namespace {

constexpr uint64_t kSecond = 1000 * 1000;
constexpr size_t kLongestMessage = 1024 * 1024;  // a list of 8 million pieces
constexpr uint32_t kMostMetadata = 8 * 1024 * 1024;
constexpr int kConnectingAtOnce = 20;
// Most addresses are dead and take a place until their time is over. As long as somebody
// waits for the film more are tried at a time, and each for less time.
constexpr int kConnectingAtFirst = 40, kMoreAtFirst = 10;
constexpr uint64_t kBeginning = 6 * 1024 * 1024;  // bytes, or three pieces
constexpr uint64_t kTailRead = 256 * 1024;        // MKV has tags and its index there, MP4 may have everything
constexpr size_t kMostKnown = 2000, kMostActive = 64;
constexpr uint8_t kOurMetadata = 1, kOurPeers = 2;  // numbers we gave to extensions
constexpr char kGreeting[] = "\x13" "BitTorrent protocol";

void put32(std::string& out, uint32_t n) {
    for (int shift = 24; shift >= 0; shift -= 8) out += static_cast<char>(n >> shift);
}
uint32_t get32(const char* p) {
    const auto* b = reinterpret_cast<const uint8_t*>(p);
    return uint32_t{b[0]} << 24 | uint32_t{b[1]} << 16 | uint32_t{b[2]} << 8 | b[3];
}
void put_message(std::string& out, uint8_t id, const std::string& body) {
    put32(out, static_cast<uint32_t>(body.size() + 1));
    out += static_cast<char>(id);
    out += body;
}
void put_block(std::string& out, uint8_t id, uint64_t piece, uint32_t begin, uint32_t size) {
    std::string body;
    put32(body, static_cast<uint32_t>(piece));
    put32(body, begin);
    put32(body, size);
    put_message(out, id, body);
}

uint64_t key_of(const Address& a) { return uint64_t{a.host} << 16 | a.port; }

// Trackers can name any address: ours and those of the home are not theirs to give.
bool is_public(uint32_t a) {
    const uint32_t first = a >> 24, two = a >> 16;
    return first != 0 && first != 10 && first != 127 && first < 224 && (a >> 22) != (100u << 2 | 1) && two != 0xA9FE && two != 0xC0A8 &&
           (a >> 20) != 0xAC1;
}

// A part of the torrent, as a file.
class FileView : public player::ByteSource {
public:
    FileView(std::shared_ptr<server::PieceBuffer> all, uint64_t offset, uint64_t length) : all_(std::move(all)), offset_(offset), length_(length) {}
    uint64_t size() const override { return length_; }
    int32_t read(uint64_t position, uint8_t* out, uint32_t size) override { return read_soon(position, out, size, 0); }
    int32_t read_soon(uint64_t position, uint8_t* out, uint32_t size, uint32_t most_ms) override {
        if (position >= length_) return 0;
        return all_->read_soon(offset_ + position, out, static_cast<uint32_t>(std::min<uint64_t>(size, length_ - position)), most_ms);
    }
    void cancel() override { all_->cancel(); }

private:
    const std::shared_ptr<server::PieceBuffer> all_;
    const uint64_t offset_, length_;
};

}  // namespace

Memory::Start Memory::find(const Hash& hash) const {
    const platform::Lock lock(mutex_);
    for (const auto& [h, start] : all_)
        if (h == hash) return start;
    return {};
}

void Memory::keep(const Hash& hash, Start start) {
    const platform::Lock lock(mutex_);
    auto at = std::find_if(all_.begin(), all_.end(), [&](const auto& a) { return a.first == hash; });
    if (at == all_.end()) at = all_.emplace(all_.begin(), hash, Start());
    all_.splice(all_.begin(), all_, at);
    if (!start.description.empty() && start.description.size() <= kLongest) at->second.description = std::move(start.description);
    if (!start.peers.empty()) at->second.peers = std::move(start.peers);
    if (all_.size() > kMost) all_.pop_back();
}

bool Torrent::beginning() const { return state_ != State::Ready || received_ < std::max<uint64_t>(kBeginning, 3 * uint64_t{info_.piece_length}); }

void Torrent::happened(uint32_t Stats::*first) {
    const platform::Lock lock(mutex_);
    if (stats_.*first == 0) stats_.*first = static_cast<uint32_t>(std::max<uint64_t>((platform::now_us() - started_us_) / 1000, 1));
}

// Who gave something, for the next time.
void Torrent::remember() {
    if (!options_.starts) return;
    std::vector<std::pair<uint64_t, uint64_t>> gave;
    for (const auto& [key, k] : known_)
        if (k.gave > 0 && !k.banned) gave.emplace_back(k.gave, key);
    std::sort(gave.rbegin(), gave.rend());
    if (gave.size() > 20) gave.resize(20);
    Memory::Start start;
    for (const auto& [bytes, key] : gave) start.peers.push_back({static_cast<uint32_t>(key >> 16), static_cast<uint16_t>(key)});
    options_.starts->keep(source_.hash, std::move(start));
}

bool Torrent::start(const Source& source) {
    stop();
    source_ = source;
    stopped_ = false;
    state_ = State::Searching;
    std::mt19937_64 random(platform::now_us() ^ reinterpret_cast<uintptr_t>(this));
    peer_id_ = "-SP1000-";
    while (peer_id_.size() < 20) peer_id_ += static_cast<char>('0' + random() % 10);
    server::prepare_sockets();
    known_.clear();
    metadata_.clear();
    metadata_done_.clear();
    suspects_.clear();
    info_ = {};
    started_us_ = platform::now_us();
    managed_us_ = received_ = counted_ = 0;
    all_rate_ = 0;
    untried_ = false;
    {
        const platform::Lock lock(mutex_);
        stats_ = {};
        buffer_ = nullptr;
        film_ = nullptr;
        error_.clear();
        file_name_.clear();
    }
    if (options_.starts) {
        auto known = options_.starts->find(source_.hash);
        for (const Address& a : known.peers) known_[key_of(a)].failures = -1;  // before all others
        metadata_ = std::move(known.description);
        if (!metadata_.empty()) metadata_arrived();
    }
    if (!thread_.start("torrent", 256 * 1024, [this] { run(); })) {
        fail("No thread for the torrent");
        return false;
    }
    trackers_.start(source_.hash, peer_id_, source_.trackers, options_.fetchers, [this](const std::vector<Address>& a) { add_peers(a); },
                    [this] { return stats().connected == 0; });
    return true;
}

void Torrent::stop() {
    leave();
    trackers_.stop();
}

void Torrent::leave() {
    stopped_ = true;
    {
        const platform::Lock lock(mutex_);
        if (buffer_) buffer_->cancel();
    }
    trackers_.ask_to_stop();
    thread_.join();
    const platform::Lock lock(mutex_);
    fresh_.clear();
    stats_.pieces = buffer_ ? buffer_->stats() : stats_.pieces;
    film_ = nullptr;
    buffer_ = nullptr;
    if (state_ != State::Failed) state_ = State::Idle;
}

void Torrent::fail(const std::string& why) {
    const platform::Lock lock(mutex_);
    error_ = why;
    state_ = State::Failed;
}

void Torrent::add_peers(const std::vector<Address>& peers) {
    const platform::Lock lock(mutex_);
    for (const Address& a : peers)
        if (a.port != 0 && fresh_.size() < kMostKnown && (options_.allow_local || is_public(a.host))) fresh_.push_back(a);
}

std::string Torrent::error() const {
    const platform::Lock lock(mutex_);
    return error_;
}
std::string Torrent::file_name() const {
    const platform::Lock lock(mutex_);
    return file_name_;
}
std::shared_ptr<player::ByteSource> Torrent::film() const {
    const platform::Lock lock(mutex_);
    return film_;
}
Stats Torrent::stats() const {
    const platform::Lock lock(mutex_);
    Stats s = stats_;
    s.state = state_;
    s.trackers = trackers_.count();
    s.answered = trackers_.answered();
    if (buffer_) s.pieces = buffer_->stats();
    return s;
}

void Torrent::run() {
    while (!stopped_ && state_ != State::Failed) {
        const uint64_t now = platform::now_us();
        bool busy = false;
        if (now - managed_us_ >= kSecond / 10) manage(now);
        // Before the peers go on with what they have.
        if (server::PieceBuffer::Job job; state_ == State::Ready && active_.size() < 2 * kMostActive && buffer_->take_awaited(job)) {
            add(job);
            sort_active();
        }
        for (auto p = peers_.begin(); p != peers_.end();) {
            if (pump(*p, now, busy)) {
                ++p;
                continue;
            }
            close(*p, p->phase != Peer::Phase::Open || (p->received == 0 && now - p->since_us < 20 * kSecond), now);
            p = peers_.erase(p);
        }
        busy |= check_pieces();
        const auto took = static_cast<uint32_t>((platform::now_us() - now) / 1000);
        if (took > 20) {
            const platform::Lock lock(mutex_);
            stats_.longest_loop_ms = std::max(stats_.longest_loop_ms, took);
        }
        if (!busy) platform::sleep_us(2000);
    }
    for (Peer& p : peers_) close(p, false, 0);
    peers_.clear();
    remember();
    for (Active& a : active_) buffer_->finish(a.job, false);
    active_.clear();
}

// Every tenth of a second.
void Torrent::manage(uint64_t now) {
    const double seconds = managed_us_ ? static_cast<double>(now - managed_us_) / kSecond : 0.1;
    managed_us_ = now;
    int connected = 0, giving = 0;
    all_rate_ += (static_cast<double>(received_ - counted_) / seconds - all_rate_) * std::min(1.0, seconds / 2);  // over about 2 s
    counted_ = received_;
    uint64_t heard_us = 0;
    bool asked = false;
    double known_rates = 0;
    int known = 0;
    for (Peer& p : peers_) {
        const double waiting = p.requests.empty() ? 0 : static_cast<double>(now - std::min(now, std::max(p.requests.front().at_us, p.gave_us)));
        p.rate = p.busy_bytes * kSecond / std::max(p.busy_us + waiting, 1000.0);
        if (p.received) known_rates += p.rate, ++known;
        connected += p.phase == Peer::Phase::Open;
        giving += p.phase == Peer::Phase::Open && !p.choked;
        heard_us = std::max(heard_us, p.heard_us);
        asked |= !p.requests.empty();
        // What waits too long is asked of somebody else. An urgent piece has no time.
        for (size_t i = 0; i < p.requests.size();) {
            const Request r = p.requests[i];
            const Active* a = active(r.piece);
            if (a && now - r.at_us < 15 * kSecond) {
                ++i;
                continue;
            }
            p.slow |= a != nullptr;
            p.lost |= now - p.heard_us > 30 * kSecond;
            release(p, r);
            put_block(p.out, 8, r.piece, r.block * kBlock, r.size);
            p.requests.erase(p.requests.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
    const auto silent_ms = static_cast<uint32_t>(asked ? (now - std::min(now, heard_us)) / 1000 : 0);
    usual_rate_ = known ? std::max(known_rates / known, 1000.0) : 50000;
    for (auto a = active_.begin(); a != active_.end();) {
        a->urgent = buffer_->urgent(a->job);
        if (a->urgent || buffer_->wanted(a->job)) {
            measure(*a);
            if (a->urgent && !a->preferred) prefer(*a);
            ++a;
            continue;
        }
        buffer_->finish(a->job, false);  // the film is read elsewhere now
        a = active_.erase(a);
    }
    if (state_ == State::Ready) {
        sort_active();
        take_sooner();
    }
    help_urgent(now);
    if (state_ == State::Searching && now - started_us_ > uint64_t{options_.give_up_ms} * 1000)
        fail(connected ? "Those who share this torrent do not say what is in it" : known_.empty() ? "Nobody was found who shares this torrent"
                                                                                                  : "None of those who share this torrent can be reached");
    admit(now);
    const platform::Lock lock(mutex_);
    stats_.known = static_cast<int>(known_.size());
    stats_.connected = connected;
    stats_.giving = giving;
    stats_.bytes_a_second = all_rate_;
    stats_.silent_ms = silent_ms;
}

void Torrent::admit(uint64_t now) {
    std::vector<Address> fresh;
    {
        const platform::Lock lock(mutex_);
        fresh.swap(fresh_);
    }
    for (const Address& a : fresh)
        if (known_.size() < kMostKnown) known_.emplace(key_of(a), Known{});
    if (!known_.empty()) happened(&Stats::found_ms);
    const bool early = beginning();
    const size_t most = static_cast<size_t>(options_.connections + (early ? kMoreAtFirst : 0));
    const int at_once = early ? kConnectingAtFirst : kConnectingAtOnce;

    int connecting = 0;
    for (const Peer& p : peers_) connecting += p.phase != Peer::Phase::Open;
    // Everybody is gone: that is our network. Those who failed meanwhile are not to blame.
    if (connecting == static_cast<int>(peers_.size()))
        for (auto& k : known_) k.second.next_us = std::min(k.second.next_us, now + 10 * kSecond);
    // Full of peers who give nothing: the one who has done so the longest makes room.
    untried_ = false;
    if (peers_.size() >= most) {
        untried_ = std::any_of(known_.begin(), known_.end(), [](const auto& k) { return !k.second.connected && !k.second.banned && k.second.failures == 0; });
        Peer* idle = nullptr;
        for (Peer& p : peers_)
            if (p.phase == Peer::Phase::Open && now - std::max(p.since_us, p.gave_us) > 30 * kSecond &&
                (!idle || std::max(p.since_us, p.gave_us) < std::max(idle->since_us, idle->gave_us)))
                idle = &p;
        const bool others = std::any_of(known_.begin(), known_.end(), [&](const auto& k) { return !k.second.connected && !k.second.banned && k.second.next_us <= now; });
        if (!idle || !others) return;
        close(*idle, true, now);
        peers_.remove_if([&](const Peer& p) { return &p == idle; });
    }
    for (;;) {
        // Those not tried yet first.
        std::pair<const uint64_t, Known>* next = nullptr;
        for (auto& k : known_)
            if (!k.second.connected && !k.second.banned && k.second.next_us <= now && (!next || k.second.failures < next->second.failures)) next = &k;
        untried_ = next && next->second.failures <= 0;
        if (!next || connecting >= at_once || peers_.size() >= most) return;
        const int socket = server::open_socket(true);
        if (socket < 0) return;  // too many are open; later
        next->second.connected = true;
        Peer& p = peers_.emplace_back();
        p.socket = socket;
        p.key = next->first;
        p.since_us = p.heard_us = p.sent_us = now;
        const int rc = server::do_not_wait(socket) < 0 ? -1 : server::connect_to(socket, static_cast<uint32_t>(p.key >> 16), static_cast<uint16_t>(p.key));
        if (rc < 0 && !server::still_connecting(rc)) {
            close(p, true, now);
            peers_.pop_back();
            continue;
        }
        p.out.assign(kGreeting, 20);
        p.out += std::string("\0\0\0\0\0\x10\0\0", 8);  // knows extensions
        p.out.append(reinterpret_cast<const char*>(source_.hash.data()), 20);
        p.out += peer_id_;
        ++connecting;
    }
}

void Torrent::close(Peer& peer, bool failed, uint64_t now) {
    release_all(peer);
    if (peer.socket >= 0) server::close_socket(peer.socket);
    peer.socket = -1;
    const auto k = known_.find(peer.key);
    if (k == known_.end()) return;
    k->second.connected = false;
    k->second.failures = failed ? std::max(k->second.failures, 0) + 1 : 0;
    // Who had too little time gets more soon.
    k->second.next_us = now + (failed && !peer.hurried ? 20 * kSecond << std::min(k->second.failures, 5) : 5 * kSecond);
    k->second.gave += peer.received;
    if (peer.liar) k->second.banned = true;
}

bool Torrent::flush(Peer& peer, uint64_t now) {
    while (!peer.out.empty()) {
        const int64_t n = server::send_some(peer.socket, peer.out.data(), peer.out.size());
        if (n <= 0) return n < 0 && (peer.phase == Peer::Phase::Connecting ? server::still_connecting(n) : server::would_wait(n));
        if (peer.phase == Peer::Phase::Connecting) peer.phase = Peer::Phase::Greeting;
        peer.out.erase(0, static_cast<size_t>(n));
        peer.sent_us = now;
    }
    return true;
}

bool Torrent::pump(Peer& peer, uint64_t now, bool& busy) {
    if (peer.liar || peer.lost || !flush(peer, now)) return false;
    if (peer.phase == Peer::Phase::Connecting) {
        const uint64_t tried = now - peer.since_us;
        peer.hurried = tried < 6 * kSecond && tried > 5 * kSecond / 2 && untried_ && beginning();
        return tried < 6 * kSecond && !peer.hurried;
    }
    if (peer.phase == Peer::Phase::Greeting && now - peer.since_us > 12 * kSecond) return false;
    if (now - peer.heard_us > 150 * kSecond) return false;
    for (int i = 0; i < 8; ++i) {  // then it is the turn of the others
        char chunk[32 * 1024];
        const int64_t n = server::receive(peer.socket, chunk, sizeof chunk);
        if (n < 0 && server::would_wait(n)) break;
        if (n <= 0) return false;
        busy = true;
        peer.heard_us = now;
        peer.in.append(chunk, static_cast<size_t>(n));
        if (!understand(peer, now)) return false;
    }
    if (peer.phase == Peer::Phase::Open) {
        if (state_ == State::Searching) ask_metadata(peer, now);
        else if (state_ == State::Ready) ask_blocks(peer, now);
        if (now - peer.sent_us > 100 * kSecond) put32(peer.out, 0);  // still here
    }
    return flush(peer, now);
}

bool Torrent::understand(Peer& peer, uint64_t now) {
    if (peer.phase == Peer::Phase::Greeting) {
        if (peer.in.size() < 68) return peer.in.compare(0, std::min<size_t>(peer.in.size(), 20), kGreeting, std::min<size_t>(peer.in.size(), 20)) == 0;
        if (peer.in.compare(0, 20, kGreeting, 20) != 0 || std::memcmp(peer.in.data() + 28, source_.hash.data(), 20) != 0) return false;
        if (peer.in.compare(48, 20, peer_id_) == 0) {  // that is us
            peer.liar = true;
            return false;
        }
        peer.phase = Peer::Phase::Open;
        happened(&Stats::reached_ms);
        if (peer.in[25] & 0x10)
            put_message(peer.out, 20, std::string("\0", 1) + "d1:md11:ut_metadatai1e6:ut_pexi2ee4:reqqi250e1:v11:Stremio PS4e");
        put_message(peer.out, 2, "");  // interested
        peer.interested = true;
        peer.used = 68;
    }
    while (peer.in.size() - peer.used >= 4) {
        const uint32_t size = get32(peer.in.data() + peer.used);
        if (size > kLongestMessage) return false;
        if (peer.in.size() - peer.used - 4 < size) break;
        if (size > 0 && !message(peer, peer.in.data() + peer.used + 4, size, now)) return false;
        peer.used += 4 + size;
    }
    peer.in.erase(0, peer.used);
    peer.used = 0;
    return true;
}

bool Torrent::has(const Peer& peer, uint64_t piece) {
    return piece / 8 < peer.pieces.size() && (static_cast<uint8_t>(peer.pieces[piece / 8]) >> (7 - piece % 8) & 1);
}

bool Torrent::message(Peer& peer, const char* data, size_t size, uint64_t now) {
    const auto id = static_cast<uint8_t>(*data++);
    --size;
    switch (id) {
        case 0:  // whatever we asked for is forgotten there
            peer.choked = true;
            release_all(peer);
            return true;
        case 1:
            peer.choked = false;
            peer.gave_us = now;
            return true;
        case 4: {
            if (size != 4) return false;
            const uint32_t piece = get32(data);
            if (piece >= kLongestMessage * 8) return false;
            if (peer.pieces.size() <= piece / 8) peer.pieces.resize(piece / 8 + 1);
            peer.pieces[piece / 8] = static_cast<char>(peer.pieces[piece / 8] | 0x80 >> piece % 8);
            return true;
        }
        case 5:
            peer.pieces.assign(data, size);
            return true;
        case 7:
            return size > 8 && block(peer, get32(data), get32(data + 4), data + 8, size - 8, now);
        case 20:
            return size > 0 && extended(peer, data, size, now);
        default:  // their wishes: we have nothing to give
            return true;
    }
}

bool Torrent::extended(Peer& peer, const char* data, size_t size, uint64_t now) {
    const auto id = static_cast<uint8_t>(*data);
    const std::string_view text(data + 1, size - 1);
    Value v;
    const size_t length = parse(text, v);
    if (length == 0) return true;
    if (id == 0) {
        peer.metadata_id = static_cast<int>(std::clamp<int64_t>(v["m"]["ut_metadata"].number_or(0), 0, 255));
        const int64_t bytes = v["metadata_size"].number_or(0);
        peer.metadata_size = bytes > 0 && bytes <= kMostMetadata ? static_cast<uint32_t>(bytes) : 0;
    } else if (id == kOurPeers) {
        std::vector<Address> more;
        const std::string_view added = v["added"].text;
        read_peers(added.data(), std::min<size_t>(added.size(), 6 * 100), more);
        add_peers(more);
    } else if (id == kOurMetadata && state_ == State::Searching) {
        const int64_t kind = v["msg_type"].number_or(-1), part = v["piece"].number_or(-1);
        const std::string_view bytes = text.substr(length);
        peer.asked_metadata_us = 0;
        if (kind == 2) peer.metadata_id = 0;  // it has none
        if (kind != 1 || part < 0 || static_cast<uint64_t>(part) >= metadata_done_.size() || peer.metadata_size != metadata_.size()) return true;
        const size_t at = static_cast<size_t>(part) * kBlock;
        if (bytes.size() != std::min<size_t>(kBlock, metadata_.size() - at)) return false;
        if (metadata_done_[static_cast<size_t>(part)] == 2) return true;
        std::memcpy(&metadata_[at], bytes.data(), bytes.size());
        metadata_done_[static_cast<size_t>(part)] = 2;
        metadata_givers_.push_back(peer.key);
        if (std::all_of(metadata_done_.begin(), metadata_done_.end(), [](uint8_t d) { return d == 2; })) metadata_arrived();
        else ask_metadata(peer, now);
    }
    return true;
}

// One part at a time from each peer. Parts: 0 not asked, 1 asked, 2 there.
void Torrent::ask_metadata(Peer& peer, uint64_t now) {
    if (peer.metadata_id == 0 || peer.metadata_size == 0 || peer.described) return;
    if (peer.asked_metadata_us != 0) {
        if (now - peer.asked_metadata_us < 5 * kSecond) return;
        for (uint8_t& d : metadata_done_) d = d == 1 ? 0 : d;  // lost
        peer.metadata_id = 0;
        return;
    }
    if (metadata_.empty()) {
        metadata_.resize(peer.metadata_size);
        metadata_done_.assign((peer.metadata_size + kBlock - 1) / kBlock, 0);
        metadata_givers_.clear();
    }
    if (peer.metadata_size != metadata_.size()) return;
    auto part = std::find(metadata_done_.begin(), metadata_done_.end(), 0);
    if (part == metadata_done_.end()) part = std::find(metadata_done_.begin(), metadata_done_.end(), 1);  // twice is quicker
    if (part == metadata_done_.end()) return;
    *part = 1;
    peer.asked_metadata_us = now;
    put_message(peer.out, 20, static_cast<char>(peer.metadata_id) + ("d8:msg_typei0e5:piecei" + std::to_string(part - metadata_done_.begin()) + "ee"));
}

void Torrent::metadata_arrived() {
    if (sha1(metadata_.data(), metadata_.size()) != source_.hash) {
        for (Peer& p : peers_)  // one of them lied, also about the size perhaps
            p.described |= std::find(metadata_givers_.begin(), metadata_givers_.end(), p.key) != metadata_givers_.end();
        metadata_.clear();
        metadata_done_.clear();
        return;
    }
    std::string error;
    if (!parse_info(metadata_, info_, error)) return fail(error);
    const int file = choose_file(info_, source_.file);
    if (file < 0) return fail("There is no film in this torrent");
    const Info::File& f = info_.files[static_cast<size_t>(file)];
    const auto fit = [&](uint64_t memory) { return static_cast<uint32_t>(std::min<uint64_t>(memory / info_.piece_length, 4096)); };
    const uint32_t places = std::max(fit(options_.memory), std::min(fit(options_.most_memory), 6u));
    if (places < 4) return fail("The pieces of this torrent are too large for the memory");
    auto buffer = std::make_shared<server::PieceBuffer>(info_.size, info_.piece_length, places);
    if (!buffer->good()) return fail("There is not enough memory for this torrent");
    buffer->end_at(f.offset + f.length);
    if (f.length > 8 * uint64_t{info_.piece_length}) buffer->expect(f.offset + f.length - std::min(kTailRead, f.length), std::min(kTailRead, f.length));
    if (options_.starts) options_.starts->keep(source_.hash, {std::move(metadata_), {}});
    metadata_ = {};
    happened(&Stats::described_ms);
    const platform::Lock lock(mutex_);
    buffer_ = buffer;
    film_ = std::make_shared<FileView>(buffer, f.offset, f.length);
    file_name_ = f.path;
    stats_.piece_length = info_.piece_length;
    if (stopped_) buffer_->cancel();
    state_ = State::Ready;
}

Torrent::Active* Torrent::active(uint64_t piece) {
    for (Active& a : active_)
        if (a.job.piece == piece) return &a;
    return nullptr;
}

void Torrent::release(Peer&, const Request& r) {
    Active* a = active(r.piece);
    if (a && r.block < a->asked.size() && a->asked[r.block] > 0) --a->asked[r.block];
}

void Torrent::release_all(Peer& peer) {
    for (const Request& r : peer.requests) release(peer, r);
    peer.requests.clear();
}

// After a jump there is still enough to ask for at the old place: what comes next at the
// new one does not wait until that is done.
void Torrent::take_sooner() {
    server::PieceBuffer::Job job;
    while (active_.size() < kMostActive) {
        uint64_t last = 0;
        for (const Active& a : active_)
            if (std::any_of(a.asked.begin(), a.asked.end(), [&](const uint8_t& n) { return n == 0 && !a.done[static_cast<size_t>(&n - a.asked.data())]; })) last = std::max(last, a.order);
        if (last == 0 || !buffer_->take_before(job, last)) return;
        add(job);
        sort_active();
    }
}

void Torrent::sort_active() {
    for (Active& a : active_) a.order = buffer_->order(a.job);
    active_.sort([](const Active& a, const Active& b) { return a.order < b.order; });
}

void Torrent::measure(Active& a) const {
    a.rate = a.best = 0;
    for (const Peer& p : peers_) {
        if (p.phase != Peer::Phase::Open || p.choked || p.slow || !has(p, a.job.piece)) continue;
        a.rate += speed(p);
        a.best = std::max(a.best, speed(p));
    }
}

void Torrent::add(const server::PieceBuffer::Job& job) {
    Active& a = active_.emplace_back();
    a.job = job;
    a.left = (job.size + kBlock - 1) / kBlock;
    a.done.assign(a.left, 0);
    a.asked.assign(a.left, 0);
    a.givers.assign(a.left, 0);
    a.urgent = buffer_->urgent(job);
    measure(a);
    if (a.urgent) prefer(a);
}

void Torrent::ask(Peer& peer, Active& a, uint32_t b, uint64_t now) {
    ++a.asked[b];
    const uint32_t size = std::min(kBlock, a.job.size - b * kBlock);
    peer.requests.push_back({a.job.piece, b, size, now});
    put_block(peer.out, 6, a.job.piece, b * kBlock, size);
}

// As many requests as it can answer in a second: fewer would leave the line empty, more
// would make an urgent piece wait behind them.
void Torrent::ask_blocks(Peer& peer, uint64_t now) {
    if (peer.choked) return;
    const auto depth = peer.slow ? 1 : peer.received == 0 ? 3 : static_cast<size_t>(std::clamp(peer.rate / kBlock + 1, 1.0, 200.0));
    // The first pieces are needed soon. They are complete when the slowest block is there:
    // each peer takes only what it can bring in the time that all of them need together.
    constexpr int kSoon = 2, kNear = 4;
    const auto in_time = [&](const Active& a, size_t blocks) {
        const double all = static_cast<double>(a.left) * kBlock / std::max(a.rate, 1.0);
        return seconds_for(peer, blocks) <= all * 1.3 + 0.2;
    };
    while (peer.requests.size() < depth) {
        bool found = false;
        // Urgent ones first, then in the order in which they are needed.
        for (const bool urgent : {true, false}) {
            int place = 0;
            for (Active& a : active_) {
                ++place;
                if (a.urgent != urgent || !has(peer, a.job.piece)) continue;
                // Who is far behind others who have it too leaves what is near to them.
                const bool laggard = (peer.slow || speed(peer) < a.best / 8) && a.best > 0;
                if (laggard && (urgent || place <= kNear)) continue;
                const bool soon = urgent || place <= kSoon;
                for (uint32_t b = 0; b < a.asked.size() && peer.requests.size() < depth; ++b) {
                    if (a.done[b] || a.asked[b] != 0) continue;
                    if (soon && !peer.requests.empty() && !in_time(a, peer.requests.size() + 1)) {
                        // Nothing else before it if its turn comes soon: a line that is
                        // always full of later pieces would never have time for this one.
                        if (urgent || in_time(a, 1)) return;
                        break;
                    }
                    ask(peer, a, b, now);
                    found = true;
                }
            }
        }
        if (found) continue;
        server::PieceBuffer::Job job;
        if (active_.size() >= kMostActive || !buffer_->take(job, 0)) return;
        add(job);
    }
}

// After a jump the peers are still busy with what comes much later, or was left behind.
void Torrent::prefer(Active& a) {
    a.preferred = true;
    if (std::none_of(a.asked.begin(), a.asked.end(), [](uint8_t n) { return n == 0; })) return;
    for (Peer& p : peers_) {
        if (p.choked || !has(p, a.job.piece)) continue;
        // The first one is probably on its way.
        for (size_t i = p.requests.size(); i-- > 1;) {
            const Request r = p.requests[i];
            if (const Active* other = active(r.piece); other && (other->urgent || (r.piece > a.job.piece && r.piece < a.job.piece + kMostActive))) continue;
            release(p, r);
            put_block(p.out, 8, r.piece, r.block * kBlock, r.size);
            p.requests.erase(p.requests.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
}

// The last blocks of a piece that somebody waits for: whoever is likely to be quicker than
// the one who was asked is asked as well. The slower of them is told to leave it.
void Torrent::help_urgent(uint64_t now) {
    for (Active& a : active_) {
        if (!a.urgent || a.left == 0) continue;
        std::vector<double> due(a.done.size(), 0);  // seconds, 0: done, or nobody is asked
        for (const Peer& p : peers_)
            for (size_t i = 0; i < p.requests.size(); ++i)
                if (const Request& r = p.requests[i]; r.piece == a.job.piece && r.block < due.size() && !a.done[r.block] && a.asked[r.block] == 1)
                    due[r.block] = seconds_for(p, i + 1);
        for (Peer& p : peers_) {
            if (p.phase != Peer::Phase::Open || p.choked || p.slow || !p.received || !has(p, a.job.piece)) continue;
            for (int n = 0; n < 4; ++n) {
                const auto last = std::max_element(due.begin(), due.end());
                if (seconds_for(p, p.requests.size() + 1) * 1.5 + 0.1 >= *last) break;
                const auto b = static_cast<uint32_t>(last - due.begin());
                *last = 0;
                if (std::none_of(p.requests.begin(), p.requests.end(), [&](const Request& r) { return r.piece == a.job.piece && r.block == b; })) ask(p, a, b, now);
            }
        }
    }
}

bool Torrent::block(Peer& peer, uint64_t piece, uint32_t begin, const char* data, size_t size, uint64_t now) {
    if (state_ != State::Ready || begin % kBlock != 0) return false;
    const uint32_t b = begin / kBlock;
    const auto r = std::find_if(peer.requests.begin(), peer.requests.end(), [&](const Request& q) { return q.piece == piece && q.block == b; });
    const bool asked = r != peer.requests.end();
    if (asked) {
        const uint64_t from = std::max(r->at_us, peer.gave_us);
        peer.busy_us += now > from ? static_cast<double>(now - from) : 0;
        peer.busy_bytes += static_cast<double>(size);
        if (peer.busy_us > 2 * kSecond) peer.busy_us /= 2, peer.busy_bytes /= 2;
        release(peer, *r);
        peer.requests.erase(r);
        peer.slow = false;
    }
    peer.received += size;
    received_ += size;
    peer.gave_us = now;
    Active* a = active(piece);
    const bool useful = a && b < a->done.size() && !a->done[b];
    if (useful && size != std::min(kBlock, a->job.size - begin)) return false;
    {
        const platform::Lock lock(mutex_);
        stats_.received += size;
        if (!useful) stats_.wasted += size;
    }
    happened(&Stats::block_ms);
    if (!useful) return true;  // too late, or not wanted any more
    std::memcpy(a->job.place + begin, data, size);
    a->done[b] = 1;
    if (a->asked[b] > 0)  // others need not send it any more
        for (Peer& p : peers_)
            for (size_t i = 0; i < p.requests.size(); ++i)
                if (p.requests[i].piece == piece && p.requests[i].block == b) {
                    put_block(p.out, 8, piece, begin, static_cast<uint32_t>(size));
                    p.requests.erase(p.requests.begin() + static_cast<std::ptrdiff_t>(i));
                    break;
                }
    a->asked[b] = 0;
    a->givers[b] = peer.key;
    --a->left;
    return true;
}

bool Torrent::check_pieces() {
    uint32_t portion = 16;  // blocks
    for (auto a = active_.begin(); a != active_.end() && portion > 0;) {
        for (; portion > 0 && a->summed < a->done.size() && a->done[a->summed]; ++a->summed, --portion) {
            const uint32_t at = a->summed * kBlock;
            a->sum.add(a->job.place + at, std::min(kBlock, a->job.size - at));
        }
        Active& one = *a++;
        if (one.summed == one.done.size()) complete(one);  // takes it out
    }
    return portion < 16;
}

void Torrent::ban(uint64_t peer) {
    known_[peer].banned = true;
    for (Peer& p : peers_) p.liar |= p.key == peer;
}

void Torrent::complete(Active& a) {
    const uint64_t piece = a.job.piece;
    const bool good = a.sum.result() == info_.hashes[static_cast<size_t>(piece)];
    if (!good || suspects_.count(piece)) {
        std::vector<uint64_t> sums(a.done.size());
        for (size_t b = 0; b < sums.size(); ++b) {
            const Hash h = sha1(a.job.place + b * kBlock, std::min<size_t>(kBlock, a.job.size - b * kBlock));
            std::memcpy(&sums[b], h.data(), sizeof sums[b]);
        }
        if (good) {
            const auto [from, to] = suspects_.equal_range(piece);
            for (auto s = from; s != to; ++s)
                for (size_t b = 0; b < sums.size(); ++b)
                    if (s->second.sums[b] != sums[b]) ban(s->second.givers[b]);
            suspects_.erase(from, to);
        } else {
            if (std::all_of(a.givers.begin(), a.givers.end(), [&](uint64_t g) { return g == a.givers[0]; })) ban(a.givers[0]);
            if (suspects_.size() < 100) suspects_.emplace(piece, Suspects{a.givers, std::move(sums)});
            const platform::Lock lock(mutex_);
            ++stats_.spoiled;
            stats_.wasted += a.job.size;
        }
    }
    buffer_->finish(a.job, good);
    if (good) happened(&Stats::piece_ms);
    active_.remove_if([&](const Active& other) { return &other == &a; });
}

std::unique_ptr<player::ByteSource> TorrentIo::open(const std::string&) {
    while (!cancelled_ && torrent_.state() == State::Searching) platform::sleep_us(20 * 1000);
    const auto film = torrent_.film();
    return cancelled_ || !film ? nullptr : server::DirectIo(film).open("");
}

void TorrentIo::cancel() {
    cancelled_ = true;
    if (const auto film = torrent_.film()) film->cancel();
}

}  // namespace torrent
