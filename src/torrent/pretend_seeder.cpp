#include "torrent/pretend_seeder.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <deque>

#include "server/socket.h"

namespace torrent {
namespace {

constexpr uint32_t kBlock = 16 * 1024;

void put32(std::string& out, uint32_t n) {
    for (int shift = 24; shift >= 0; shift -= 8) out += static_cast<char>(n >> shift);
}
uint32_t get32(const std::string& in, size_t at) {
    uint32_t n = 0;
    for (size_t i = 0; i < 4; ++i) n = n << 8 | static_cast<uint8_t>(in[at + i]);
    return n;
}
std::string message(uint8_t id, const std::string& body) {
    std::string out;
    put32(out, static_cast<uint32_t>(body.size() + 1));
    out += static_cast<char>(id);
    return out + body;
}

bool receive_all(int socket, std::string& out, size_t size) {
    out.resize(size);
    for (size_t done = 0; done < size;) {
        const int64_t n = server::receive(socket, &out[done], size - done);
        if (n <= 0) return false;
        done += static_cast<size_t>(n);
    }
    return true;
}

}  // namespace

std::string describe_file(player::ByteSource& file, const std::string& name, uint32_t piece_length) {
    std::string hashes;
    std::vector<uint8_t> piece(piece_length);
    for (uint64_t at = 0; at < file.size(); at += piece_length) {
        const int32_t n = file.read(at, piece.data(), static_cast<uint32_t>(std::min<uint64_t>(piece_length, file.size() - at)));
        if (n <= 0) return "";
        const Hash h = sha1(piece.data(), static_cast<size_t>(n));
        hashes.append(reinterpret_cast<const char*>(h.data()), h.size());
    }
    return "d6:lengthi" + std::to_string(file.size()) + "e4:name" + std::to_string(name.size()) + ":" + name + "12:piece lengthi" +
           std::to_string(piece_length) + "e6:pieces" + std::to_string(hashes.size()) + ":" + hashes + "e";
}

PretendSeeder::PretendSeeder(std::shared_ptr<player::ByteSource> file, std::string info, uint32_t piece_length, Manners manners)
    : file_(std::move(file)), info_(std::move(info)), hash_(sha1(info_.data(), info_.size())), piece_length_(piece_length), manners_(manners) {}

bool PretendSeeder::start() {
    uint32_t where = 0;
    server::prepare_sockets();
    listener_ = server::open_socket(true);
    stopped_ = false;
    if (listener_ >= 0 && server::bind_to(listener_, server::kLoopback, 0) >= 0 && server::listen_on(listener_, 4) >= 0 &&
        server::own_address(listener_, where, port_) >= 0 && thread_.start("seeder", 128 * 1024, [this] { run(); }))
        return true;
    if (listener_ >= 0) server::close_socket(listener_);
    listener_ = -1;
    return false;
}

void PretendSeeder::stop() {
    if (listener_ < 0) return;
    stopped_ = true;
    {
        const platform::Lock lock(mutex_);
        if (client_ >= 0) server::shut_down(client_);
    }
    server::shut_down(listener_);
    if (const int knock = server::open_socket(true); knock >= 0) {
        server::connect_to(knock, server::kLoopback, port_);
        server::close_socket(knock);
    }
    thread_.join();
    server::close_socket(listener_);
    listener_ = -1;
}

void PretendSeeder::run() {
    while (!stopped_) {
        const int client = server::accept_from(listener_);
        if (client < 0) {
            platform::sleep_us(20 * 1000);
            continue;
        }
        {
            const platform::Lock lock(mutex_);
            client_ = client;
        }
        const bool gone = manners_.quit_after && blocks_ >= manners_.quit_after;
        if (!stopped_ && !gone) serve(client);
        const platform::Lock lock(mutex_);
        client_ = -1;
        server::close_socket(client);
    }
}

bool PretendSeeder::send_all(int socket, const std::string& data) {
    for (size_t done = 0; done < data.size() && !stopped_;) {
        const int64_t n = server::send_some(socket, data.data() + done, data.size() - done);
        if (n < 0 && server::would_wait(n)) {
            platform::sleep_us(1000);
            continue;
        }
        if (n <= 0) return false;
        done += static_cast<size_t>(n);
    }
    return !stopped_;
}

void PretendSeeder::serve(int socket) {
    std::string in;
    if (!receive_all(socket, in, 68) || std::memcmp(in.data() + 28, hash_.data(), 20) != 0) return;
    std::string out = std::string("\x13" "BitTorrent protocol") + std::string("\0\0\0\0\0\x10\0\0", 8);
    out.append(reinterpret_cast<const char*>(hash_.data()), 20);
    out += "-PRETEND-SEEDER-" + std::to_string(1000 + port_ % 9000);
    out += message(20, std::string("\0", 1) + "d1:md11:ut_metadatai3ee13:metadata_sizei" + std::to_string(info_.size()) + "ee");
    const uint64_t pieces = (file_->size() + piece_length_ - 1) / piece_length_;
    std::string bits(static_cast<size_t>((pieces + 7) / 8), '\0');
    for (uint64_t p = 0; p < pieces; ++p) bits[p / 8] = static_cast<char>(bits[p / 8] | 0x80 >> p % 8);
    out += message(5, bits) + message(1, "");
    if (!send_all(socket, out)) return;
    if (server::do_not_wait(socket) < 0) return;
    uint64_t free_at_us = 0;
    std::deque<std::pair<std::string, uint64_t>> wishes;  // piece, place and length, 12 bytes; not before
    in.clear();
    while (!stopped_) {
        char chunk[4096];
        const int64_t n = server::receive(socket, chunk, sizeof chunk);
        if (n == 0 || (n < 0 && !server::would_wait(n))) return;
        if (n > 0) in.append(chunk, static_cast<size_t>(n));
        while (in.size() >= 4) {
            const uint32_t size = get32(in, 0);
            if (size > 64 * 1024) return;
            if (in.size() < 4 + size) break;
            const std::string body = in.substr(4, size);
            in.erase(0, 4 + size);
            if (size == 13 && body[0] == 6) wishes.emplace_back(body.substr(1), platform::now_us() + uint64_t{manners_.far_ms} * 1000);
            if (size == 13 && body[0] == 8) 
                wishes.erase(std::remove_if(wishes.begin(), wishes.end(), [&](const auto& w) { return w.first == body.substr(1); }), wishes.end());
            if (size > 2 && body[0] == 20 && body[1] == 3 && !send_all(socket, part_of_description(body))) return;
        }
        if (wishes.empty() || platform::now_us() < std::max(free_at_us, wishes.front().second)) {
            if (n < 0) platform::sleep_us(2000);
            continue;
        }
        const std::string wish = wishes.front().first;
        wishes.pop_front();
        const uint32_t length = get32(wish, 8);
        std::string data(std::min(length, kBlock), '\0');
        if (length == 0 || length > kBlock ||
            file_->read(uint64_t{get32(wish, 0)} * piece_length_ + get32(wish, 4), reinterpret_cast<uint8_t*>(data.data()), length) != static_cast<int32_t>(length))
            return;
        const uint32_t count = ++blocks_;
        if (manners_.break_every && count % manners_.break_every == 0) data[data.size() / 2] = static_cast<char>(~data[data.size() / 2]);
        if (!send_all(socket, message(7, wish.substr(0, 8) + data))) return;
        if (manners_.bytes_a_second) free_at_us = std::max(free_at_us, platform::now_us() - 10000) + uint64_t{length} * 1000000 / manners_.bytes_a_second;
        if (manners_.quit_after && count >= manners_.quit_after) return;
    }
}

std::string PretendSeeder::part_of_description(const std::string& wish) const {
    const size_t at = wish.find("5:piecei");
    const size_t part = at == std::string::npos ? info_.size() : std::strtoul(wish.c_str() + at + 8, nullptr, 10);
    if (part >= info_.size() / kBlock + 1) return "";
    return message(20, "\1d8:msg_typei1e5:piecei" + std::to_string(part) + "e10:total_sizei" + std::to_string(info_.size()) + "ee" +
                           info_.substr(part * kBlock, kBlock));
}

bool PretendTracker::start() {
    uint32_t where = 0;
    socket_ = server::open_socket(false);
    stopped_ = false;
    if (socket_ >= 0 && server::bind_to(socket_, server::kLoopback, 0) >= 0 && server::own_address(socket_, where, port_) >= 0 &&
        server::do_not_wait(socket_) >= 0 && thread_.start("tracker", 64 * 1024, [this] { run(); }))
        return true;
    if (socket_ >= 0) server::close_socket(socket_);
    socket_ = -1;
    return false;
}

void PretendTracker::stop() {
    if (socket_ < 0) return;
    stopped_ = true;
    thread_.join();
    server::close_socket(socket_);
    socket_ = -1;
}

void PretendTracker::run() {
    while (!stopped_) {
        std::string in(256, '\0');
        uint32_t address = 0;
        uint16_t port = 0;
        const int64_t n = server::receive_from(socket_, in.data(), in.size(), address, port);
        if (n < 16) {
            platform::sleep_us(5 * 1000);
            continue;
        }
        const uint32_t action = get32(in, 8);
        std::string out;
        put32(out, action);
        out += in.substr(12, 4);
        if (action == 0) {
            out += "a number";
        } else if (n >= 98) {
            ++asked_;
            put32(out, 1800);
            put32(out, 0);
            put32(out, static_cast<uint32_t>(ports_.size()));
            for (const uint16_t p : ports_) {
                put32(out, server::kLoopback);
                out += static_cast<char>(p >> 8);
                out += static_cast<char>(p & 255);
            }
        }
        server::send_to(socket_, out.data(), out.size(), address, port);
    }
}

}  // namespace torrent
