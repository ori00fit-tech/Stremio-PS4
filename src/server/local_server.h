// A small HTTP server inside the application: it gives films to our own player at
// 127.0.0.1. It is bound to that address, so no other device can reach it.
//
//   /health        {"streams":1,"connections":2,"requests":17}
//   /stream/<id>   the film, whole (200) or a part (206)
//   /status/<id>   {"size":...,"sent":...,"requests":...}
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <string>

#include "platform/threads.h"
#include "player/byte_source.h"

namespace server {

struct Request {
    std::string method, path, range;
    bool keep = true;  // the connection, for the next request
};
// `head`: up to and with the empty line. False when it is no HTTP request.
bool parse_request(const std::string& head, Request& out);

enum class Range { Whole, Part, Impossible };
// What `value`, like "bytes=100-", asks of a file. Several ranges, or what cannot be
// understood, mean the whole file, as the standard allows.
Range parse_range(const std::string& value, uint64_t size, uint64_t& first, uint64_t& last);

class LocalServer {
public:
    struct Stats {
        uint32_t connections = 0, requests = 0, refused = 0;  // connections: open now
        uint64_t sent = 0;
    };

    ~LocalServer() { stop(); }

    // False: error() and failed_step() tell why.
    bool start();
    // Ends all connections, also those that wait for a film.
    void stop();
    int error() const { return error_; }
    const char* failed_step() const { return step_; }

    std::string address() const;  // "http://127.0.0.1:<port>"
    uint16_t port() const { return port_; }

    // Returns the address of the film. It is read on several threads at a time.
    std::string add(std::shared_ptr<player::ByteSource> film);
    // Those who are reading it are cut off.
    void remove(const std::string& address);
    Stats stats() const;

private:
    static constexpr size_t kMostConnections = 16;
    struct Film {
        explicit Film(std::shared_ptr<player::ByteSource> s) : source(std::move(s)) {}
        const std::shared_ptr<player::ByteSource> source;
        std::atomic<uint64_t> sent{0};
        std::atomic<uint32_t> requests{0};
        std::atomic<bool> removed{false};
    };
    struct Connection {
        int socket = -1;
        std::atomic<bool> done{false};
        platform::Thread thread;  // last
    };

    void accept_all();
    void serve(int socket);
    bool answer(int socket, const Request& request);  // false: close the connection
    bool send_film(int socket, const Request& request, Film& film);
    bool send_text(int socket, const Request& request, const char* status, const std::string& body);
    bool send_all(int socket, const void* data, size_t size);
    std::shared_ptr<Film> film(const std::string& path, const char* folder);
    void drop_finished();  // with the lock

    int listener_ = -1;
    uint16_t port_ = 0;
    int error_ = 0;
    const char* step_ = "";
    std::atomic<bool> stopping_{false};
    std::atomic<uint32_t> requests_{0}, refused_{0};
    std::atomic<uint64_t> sent_{0};
    platform::Thread acceptor_;

    mutable platform::Mutex mutex_{"local server"};  // guards what follows
    std::list<Connection> connections_;
    std::map<uint32_t, std::shared_ptr<Film>> films_;
    uint32_t next_id_ = 1;
};

}  // namespace server
