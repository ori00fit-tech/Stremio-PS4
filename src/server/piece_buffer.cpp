#include "server/piece_buffer.h"

#include <algorithm>
#include <cstring>
#include <new>

namespace server {
namespace {
constexpr uint32_t kLookUs = 100 * 1000;     // nobody sleeps longer without looking around
constexpr uint64_t kSameTime = 24;           // reads: heads that are used in turns
constexpr uint32_t kExpected = 12;           // pieces that come before a wrong guess is forgotten
constexpr uint32_t kLarge = 1024 * 1024;     // a piece that takes a while: the next one is begun with it
}  // namespace

PieceBuffer::PieceBuffer(uint64_t size, uint32_t piece_size, uint32_t places)
    : size_(size),
      pieces_((size + piece_size - 1) / piece_size),
      piece_size_(piece_size),
      end_(pieces_),
      places_(std::max(places, 4u)),
      data_(new (std::nothrow) uint8_t[places_.size() * piece_size]) {
    stats_.places = static_cast<uint32_t>(places_.size());
}

void PieceBuffer::expect(uint64_t position, uint64_t size) {
    const platform::Lock lock(mutex_);
    if (size == 0 || places_.size() < 8) return;  // too few to give one away
    for (uint64_t p = position / piece_size_; p < end_ && p * piece_size_ < position + size && expected_.size() < places_.size() / 4; ++p) expected_.push_back(p);
    needed_.wake_all();
}

uint32_t PieceBuffer::length(uint64_t piece) const {
    return static_cast<uint32_t>(std::min<uint64_t>(piece_size_, size_ - piece * piece_size_));
}

int PieceBuffer::find(uint64_t piece) const {
    const auto at = index_.find(piece);
    return at == index_.end() ? -1 : at->second;
}

const PieceBuffer::Head& PieceBuffer::main_head() const {
    return *std::max_element(heads_, heads_ + kHeads, [](const Head& a, const Head& b) { return a.used < b.used; });
}

// The player reads with several connections at a time, so "on" is not exactly the next byte.
// `rest`: what the same read wants after that. It is certain to be needed.
void PieceBuffer::move_head(uint64_t position, uint32_t size, uint32_t rest) {
    const uint64_t near = uint64_t{piece_size_} * places_.size() / 2;
    Head* head = nullptr;
    for (Head& h : heads_)
        if (h.used && position + near >= h.next && position <= h.next + near && (!head || h.used > head->used)) head = &h;
    const auto most = static_cast<uint32_t>(places_.size() - 2);  // one being read, one for a jump
    if (head) {
        if (position + size > head->next && (position + size) / piece_size_ != head->next / piece_size_) head->ahead = std::min(most, head->ahead * 2);
    } else {
        head = std::min_element(heads_, heads_ + kHeads, [](const Head& a, const Head& b) { return a.used < b.used; });
        head->ahead = piece_size_ >= kLarge && most >= 4 ? 2 : 1;
    }
    head->next = position + size;
    head->used = ++tick_;
    if (rest > 0) head->ahead = std::max<uint32_t>(head->ahead, static_cast<uint32_t>(std::min<uint64_t>(most, (head->next + rest - 1) / piece_size_ - head->next / piece_size_)));
}

// The heads that are used at the same time share the memory.
bool PieceBuffer::in_reach(uint64_t piece) const {
    if (std::find(expected_.begin(), expected_.end(), piece) != expected_.end()) return true;
    uint32_t together = 0;
    for (const Head& h : heads_) together += h.used && h.used + kSameTime >= tick_;
    const uint32_t most = (static_cast<uint32_t>(places_.size()) - 2) / std::max(together, 1u);
    for (const Head& h : heads_) {
        if (!h.used || (h.used + kSameTime < tick_ && &h != &main_head())) continue;
        const uint64_t from = h.next / piece_size_;
        if (piece >= from && piece <= from + std::min(h.ahead, std::max(most, 1u))) return true;
    }
    return false;
}

bool PieceBuffer::awaited(uint64_t piece) const { return std::find(awaited_.begin(), awaited_.end(), piece) != awaited_.end(); }

// The place that is missed least, -1 for none. Only for a reader who waits may something
// go that is still to be read.
int PieceBuffer::place_for(bool urgent) const {
    int best = -1, best_rank = 0, free = 0;
    for (size_t i = 0; i < places_.size(); ++i) {
        const Place& p = places_[i];
        if (p.state == State::Loading) continue;
        ++free;
        const int rank = p.state == State::Empty ? 0 : awaited(p.piece) ? 3 : in_reach(p.piece) ? 2 : 1;
        if (rank == 3 || (rank == 2 && !urgent)) continue;
        const Place* b = best < 0 ? nullptr : &places_[static_cast<size_t>(best)];
        // Of what is still to be read, the last; of the rest, what was used longest ago.
        if (!b || rank < best_rank || (rank == best_rank && (rank == 2 ? p.piece > b->piece : p.used < b->used))) {
            best = static_cast<int>(i);
            best_rank = rank;
        }
    }
    return !urgent && free < 2 ? -1 : best;
}

bool PieceBuffer::choose(uint64_t& piece, int& place, bool only_awaited) const {
    // Those who wait first, and of them those where the film is read now: others may have
    // been left behind by a jump.
    const Head& main = main_head();
    const uint64_t near = uint64_t{piece_size_} * places_.size() / 2;
    bool found = false, found_near = false;
    for (const uint64_t p : awaited_) {
        if (find(p) >= 0) continue;
        const uint64_t at = p * piece_size_;
        const bool is_near = at + near >= main.next && at <= main.next + near;
        if (!found || (is_near && !found_near) || (is_near == found_near && p < piece)) piece = p, found_near = is_near;
        found = true;
    }
    if (found && (place = place_for(true)) >= 0) return true;
    if (only_awaited) return false;
    if (!main.used || (place = place_for(false)) < 0) return false;
    // Then what comes next, at the head used last before the others.
    std::vector<const Head*> order;
    for (const Head& h : heads_)
        if (h.used) order.push_back(&h);
    std::sort(order.begin(), order.end(), [](const Head* a, const Head* b) { return a->used > b->used; });
    for (const Head* h : order)
        for (uint64_t p = h->next / piece_size_; p < end_ && in_reach(p) && p <= h->next / piece_size_ + h->ahead; ++p)
            if (find(p) < 0) {
                piece = p;
                return true;
            }
    for (const uint64_t p : expected_)
        if (find(p) < 0) {
            piece = p;
            return true;
        }
    return false;
}

int32_t PieceBuffer::read_soon(uint64_t position, uint8_t* out, uint32_t size, uint32_t most_ms) {
    if (position >= size_) return 0;
    size = static_cast<uint32_t>(std::min<uint64_t>(size, size_ - position));
    uint32_t done = 0;
    uint64_t since = 0, since_last = 0;  // when it began to wait, at all and for this piece
    const platform::Lock lock(mutex_);
    uint64_t moved_to = UINT64_MAX;
    while (done < size && !cancelled_) {
        const uint64_t at = position + done, piece = at / piece_size_;
        // Piece by piece: what comes after a large read is not wanted before the read itself.
        if (piece != moved_to) {
            moved_to = piece;
            const auto now = static_cast<uint32_t>(std::min<uint64_t>(size - done, (piece + 1) * piece_size_ - at));
            move_head(at, now, size - done - now);
            needed_.wake_all();
        }
        const int i = find(piece);
        if (i >= 0 && places_[static_cast<size_t>(i)].state == State::Ready) {
            const auto offset = static_cast<uint32_t>(at % piece_size_);
            const uint32_t n = std::min(size - done, length(piece) - offset);
            std::memcpy(out + done, &data_[static_cast<size_t>(i) * piece_size_ + offset], n);
            places_[static_cast<size_t>(i)].used = ++tick_;
            expected_.erase(std::remove(expected_.begin(), expected_.end(), piece), expected_.end());
            done += n;
            since_last = 0;
            continue;
        }
        const uint64_t now = platform::now_us();
        if (!since) {
            since = now;
            ++stats_.waits;
        }
        if (!since_last) since_last = now;
        if (most_ms && now - since_last > uint64_t{most_ms} * 1000) break;
        awaited_.push_back(piece);
        needed_.wake_all();
        arrived_.wait_for(mutex_, kLookUs);
        awaited_.erase(std::find(awaited_.begin(), awaited_.end(), piece));
    }
    if (since) stats_.longest_wait_ms = std::max(stats_.longest_wait_ms, static_cast<uint32_t>((platform::now_us() - since) / 1000));
    return done == size ? static_cast<int32_t>(done) : -1;
}

void PieceBuffer::cancel() {
    const platform::Lock lock(mutex_);
    cancelled_ = true;
    arrived_.wake_all();
    needed_.wake_all();
}

bool PieceBuffer::cancelled() const {
    const platform::Lock lock(mutex_);
    return cancelled_;
}

void PieceBuffer::load(uint64_t piece, int place, Job& job) {
    Place& p = places_[static_cast<size_t>(place)];
    if (p.state != State::Empty) index_.erase(p.piece);
    p = {State::Loading, piece, ++tick_};
    index_[piece] = place;
    job = {piece, &data_[static_cast<size_t>(place) * piece_size_], length(piece)};
}

bool PieceBuffer::take_awaited(Job& job) {
    const platform::Lock lock(mutex_);
    uint64_t piece = 0;
    int place = -1;
    if (cancelled_ || awaited_.empty() || !choose(piece, place, true)) return false;
    load(piece, place, job);
    return true;
}

bool PieceBuffer::take(Job& job, uint32_t wait_ms) {
    const uint64_t until = platform::now_us() + uint64_t{wait_ms} * 1000;
    const platform::Lock lock(mutex_);
    for (;;) {
        if (cancelled_) return false;
        uint64_t piece = 0;
        int place = -1;
        if (choose(piece, place)) {
            load(piece, place, job);
            return true;
        }
        const uint64_t now = platform::now_us();
        if (now >= until) return false;
        needed_.wait_for(mutex_, static_cast<uint32_t>(std::min<uint64_t>(until - now, kLookUs)));
    }
}

bool PieceBuffer::wanted(const Job& job) const {
    const platform::Lock lock(mutex_);
    if (cancelled_) return false;
    if (awaited(job.piece) || in_reach(job.piece)) return true;
    return std::all_of(awaited_.begin(), awaited_.end(), [&](uint64_t p) { return find(p) >= 0; });
}

bool PieceBuffer::urgent(const Job& job) const {
    const platform::Lock lock(mutex_);
    return awaited(job.piece);
}

uint64_t PieceBuffer::order(const Job& job) const {
    const platform::Lock lock(mutex_);
    return order_of(job.piece);
}

bool PieceBuffer::take_before(Job& job, uint64_t order) {
    const platform::Lock lock(mutex_);
    uint64_t piece = 0;
    int place = -1;
    if (cancelled_ || !choose(piece, place) || order_of(piece) >= order) return false;
    load(piece, place, job);
    return true;
}

uint64_t PieceBuffer::order_of(uint64_t piece) const {
    if (awaited(piece)) return 0;
    uint64_t best = UINT64_MAX;
    if (!in_reach(piece)) return best;
    for (const Head& h : heads_) {
        const uint64_t from = h.next / piece_size_;
        if (!h.used || piece < from || piece > from + h.ahead) continue;
        // At the head used last before the others.
        const auto newer = static_cast<uint64_t>(std::count_if(heads_, heads_ + kHeads, [&](const Head& o) { return o.used > h.used; }));
        best = std::min(best, 1 + (newer << 40) + piece - from);
    }
    return best;
}

void PieceBuffer::finish(const Job& job, bool good) {
    const platform::Lock lock(mutex_);
    const int i = find(job.piece);
    if (i < 0) return;
    places_[static_cast<size_t>(i)].state = good ? State::Ready : State::Empty;
    if (!good) index_.erase(job.piece);
    if (good) {
        if (++stats_.fetched >= kExpected) expected_.clear();
    } else if (awaited(job.piece) || in_reach(job.piece)) {
        ++stats_.spoiled;
    } else {
        ++stats_.unwanted;
    }
    arrived_.wake_all();
    needed_.wake_all();
}

PieceBuffer::Stats PieceBuffer::stats() const {
    const platform::Lock lock(mutex_);
    Stats s = stats_;
    for (const Place& p : places_) s.held += p.state == State::Ready;
    return s;
}

}  // namespace server
