#include "server/capacity.h"

#include <cstdio>
#include <vector>

#include "platform/threads.h"
#include "server/socket.h"

namespace server {
namespace {

constexpr size_t kBlock = 16 * 1024;  // what peers send at a time

struct Socket {
    explicit Socket(int s) : id(s) {}
    ~Socket() { if (id >= 0) close_socket(id); }
    Socket(Socket&& other) noexcept : id(other.id) { other.id = -1; }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    int id;
};

std::string failure(const char* step, int64_t error) {
    char text[64];
    std::snprintf(text, sizeof text, "%s 0x%08X", step, static_cast<unsigned>(error));
    return text;
}

// Neither side waits, so a lost byte cannot stop the measurement.
bool carries_block(int from, int to, uint8_t seed) {
    std::vector<uint8_t> out(kBlock), in(kBlock);
    for (size_t i = 0; i < kBlock; ++i) out[i] = static_cast<uint8_t>(i * 7 + seed);
    size_t sent = 0, got = 0;
    for (int tries = 0; got < kBlock && tries < 2000; ++tries) {
        if (sent < kBlock) {
            const int64_t n = send_some(from, out.data() + sent, kBlock - sent);
            if (n < 0 && !would_wait(n)) return false;
            if (n > 0) sent += static_cast<size_t>(n);
        }
        const int64_t n = receive(to, in.data() + got, kBlock - got);
        if (n == 0 || (n < 0 && !would_wait(n))) return false;
        if (n > 0) got += static_cast<size_t>(n);
        else platform::sleep_us(200);
    }
    return got == kBlock && in == out;
}

// Ends a call that waits although it was told not to.
bool returns_at_once(int socket) {
    platform::Mutex mutex("no waiting");
    platform::Condition changed("no waiting");
    bool done = false, late = false;
    platform::Thread guard;
    if (!guard.start("no waiting", 64 * 1024, [&] {
            const platform::Lock lock(mutex);
            for (int i = 0; i < 20 && !done; ++i) changed.wait_for(mutex, 50 * 1000);
            if (done) return;
            late = true;
            shut_down(socket);
        }))
        return false;
    char byte;
    const int64_t rc = receive(socket, &byte, 1);
    {
        const platform::Lock lock(mutex);
        done = true;
        changed.wake_all();
    }
    guard.join();
    return !late && would_wait(rc);
}

bool datagrams_work() {
    const Socket a(open_socket(false)), b(open_socket(false));
    uint32_t address = 0;
    uint16_t port = 0;
    if (a.id < 0 || b.id < 0 || bind_to(a.id, kLoopback, 0) < 0 || own_address(a.id, address, port) < 0 ||
        connect_to(b.id, kLoopback, port) < 0 || do_not_wait(a.id) < 0 || send_some(b.id, "peer", 4) != 4)
        return false;
    char text[8];
    for (int tries = 0; tries < 200; ++tries) {
        const int64_t n = receive(a.id, text, sizeof text);
        if (n >= 0) return n == 4;
        if (!would_wait(n)) return false;
        platform::sleep_us(1000);
    }
    return false;
}

}  // namespace

Capacity measure_capacity(int connections) {
    Capacity c;
    c.asked = connections;
    const uint64_t start = platform::now_us();
    prepare_sockets();
    const Socket listener(open_socket(true));
    uint32_t address = 0;
    uint16_t port = 0;
    int rc = listener.id;
    if (rc >= 0) rc = bind_to(listener.id, kLoopback, 0);
    if (rc >= 0) rc = listen_on(listener.id, 16);
    if (rc >= 0) rc = own_address(listener.id, address, port);
    if (rc < 0) {
        c.stopped_by = failure("listening", rc);
        return c;
    }
    std::vector<Socket> ours, theirs;
    for (int i = 0; i < connections; ++i) {
        Socket out(open_socket(true));
        if (out.id < 0) {
            c.stopped_by = failure("socket", out.id);
            break;
        }
        if (const int e = connect_to(out.id, kLoopback, port); e < 0) {
            c.stopped_by = failure("connect", e);
            break;
        }
        Socket in(accept_from(listener.id));
        if (in.id < 0) {
            c.stopped_by = failure("accept", in.id);
            break;
        }
        if (i == 0) {
            const int e = do_not_wait(in.id);
            c.no_waiting = e >= 0 && returns_at_once(in.id);
            if (!c.no_waiting) c.stopped_by = failure("without waiting", e);
        }
        ours.push_back(std::move(out));
        theirs.push_back(std::move(in));
        if (!c.no_waiting) break;
        do_not_wait(ours.back().id);
        do_not_wait(theirs.back().id);
    }
    c.connections = static_cast<int>(ours.size());
    for (size_t i = 0; c.no_waiting && i < ours.size(); ++i)
        c.answered += carries_block(ours[i].id, theirs[i].id, static_cast<uint8_t>(i));
    c.datagrams = datagrams_work();
    c.milliseconds = static_cast<uint32_t>((platform::now_us() - start) / 1000);
    return c;
}

uint32_t network_address() {
    const Socket s(open_socket(false));
    uint32_t address = 0;
    uint16_t port = 0;
    // UDP: this only chooses the way. The address is one kept for documentation.
    if (s.id < 0 || connect_to(s.id, 0xC0000201, 9) < 0 || own_address(s.id, address, port) < 0) return 0;
    return address;
}

bool is_open(uint32_t address, uint16_t port) {
    const Socket s(open_socket(true));
    return s.id >= 0 && connect_to(s.id, address, port) >= 0;
}

}  // namespace server
