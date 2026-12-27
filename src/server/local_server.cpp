#include "server/local_server.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <vector>

#include "server/socket.h"

namespace server {
namespace {

constexpr size_t kMostHead = 8 * 1024;
constexpr size_t kPiece = 128 * 1024;  // read and sent at a time
// The player gives a request up after 15 s and sends it again. Nobody must be left who
// waits for an answer that no one reads any more, so this has to be shorter.
constexpr uint32_t kPatienceMs = 6 * 1000;

std::string lower(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

std::string trimmed(const std::string& text) {
    const size_t from = text.find_first_not_of(" \t");
    return from == std::string::npos ? "" : text.substr(from, text.find_last_not_of(" \t") + 1 - from);
}

// Digits only. False when there are none, others, or too many.
bool number(const std::string& text, uint64_t& out) {
    if (text.empty() || text.size() > 18) return false;
    out = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return false;
        out = out * 10 + static_cast<uint64_t>(c - '0');
    }
    return true;
}

std::string head(const char* status, const std::string& type, uint64_t length, const std::string& more, bool keep) {
    return std::string("HTTP/1.1 ") + status + "\r\nContent-Type: " + type + "\r\nContent-Length: " + std::to_string(length) +
           "\r\n" + more + (keep ? "Connection: keep-alive\r\n\r\n" : "Connection: close\r\n\r\n");
}

}  // namespace

bool parse_request(const std::string& text, Request& out) {
    out = {};
    const size_t end = text.find("\r\n");
    if (end == std::string::npos) return false;
    const size_t method = text.find(' '), path = method == std::string::npos ? method : text.find(' ', method + 1);
    if (path == std::string::npos || path > end || method == 0) return false;
    const std::string version = text.substr(path + 1, end - path - 1);
    if (version != "HTTP/1.1" && version != "HTTP/1.0") return false;
    out.method = text.substr(0, method);
    out.path = text.substr(method + 1, path - method - 1);
    if (out.path.empty() || out.path[0] != '/') return false;
    out.path = out.path.substr(0, out.path.find('?'));
    out.keep = version == "HTTP/1.1";
    for (size_t at = end + 2; at < text.size();) {
        const size_t line = text.find("\r\n", at);
        if (line == std::string::npos || line == at) break;
        const size_t colon = text.find(':', at);
        if (colon == std::string::npos || colon > line) return false;
        const std::string name = lower(text.substr(at, colon - at)), value = trimmed(text.substr(colon + 1, line - colon - 1));
        if (name == "range") out.range = value;
        if (name == "connection") out.keep = lower(value) == "close" ? false : lower(value) == "keep-alive" ? true : out.keep;
        // The rest would be taken for the next request.
        if (name == "transfer-encoding" || (name == "content-length" && value != "0")) return false;
        at = line + 2;
    }
    return true;
}

Range parse_range(const std::string& value, uint64_t size, uint64_t& first, uint64_t& last) {
    first = 0;
    last = size ? size - 1 : 0;
    const size_t dash = value.find('-');
    if (lower(value.substr(0, 6)) != "bytes=" || dash == std::string::npos) return Range::Whole;
    const std::string from = trimmed(value.substr(6, dash - 6)), to = trimmed(value.substr(dash + 1));
    uint64_t a = 0, b = 0;
    if (from.empty()) {  // the last so many bytes
        if (!number(to, b)) return Range::Whole;
        if (b == 0 || size == 0) return Range::Impossible;
        first = size - std::min(b, size);
        return Range::Part;
    }
    if (!number(from, a) || (!to.empty() && (!number(to, b) || b < a))) return Range::Whole;
    if (a >= size) return Range::Impossible;
    first = a;
    if (!to.empty()) last = std::min(b, size - 1);
    return Range::Part;
}

bool LocalServer::start() {
    stop();
    stopping_ = false;
    const auto step = [&](const char* name, int rc) {
        step_ = name;
        error_ = rc;
        return rc >= 0;
    };
    uint32_t where = 0;
    if (step("signals", prepare_sockets()) && step("socket", listener_ = open_socket(true)) &&
        step("bind", bind_to(listener_, kLoopback, 0)) && step("listen", listen_on(listener_, 16)) &&
        step("getsockname", own_address(listener_, where, port_)) &&
        step("address", where == kLoopback && port_ != 0 ? 0 : -1) &&
        step("thread", acceptor_.start("server", 128 * 1024, [this] { accept_all(); }) ? 0 : -1))
        return true;
    if (listener_ >= 0) close_socket(listener_);
    listener_ = -1;
    port_ = 0;
    return false;
}

void LocalServer::stop() {
    if (listener_ < 0) return;
    stopping_ = true;
    {
        const platform::Lock lock(mutex_);
        for (const auto& [id, film] : films_) {
            film->removed = true;
            film->source->cancel();
        }
        films_.clear();
    }
    shut_down(listener_);
    // Not every system ends the waiting for that, but a visitor always does.
    if (const int knock = open_socket(true); knock >= 0) {
        connect_to(knock, kLoopback, port_);
        close_socket(knock);
    }
    acceptor_.join();
    close_socket(listener_);
    listener_ = -1;
    port_ = 0;
    // Nobody adds any more. Each thread closes its own socket under the lock.
    {
        const platform::Lock lock(mutex_);
        for (auto& c : connections_)
            if (c.socket >= 0) shut_down(c.socket);
    }
    connections_.clear();
}

std::string LocalServer::address() const { return "http://127.0.0.1:" + std::to_string(port_); }

std::string LocalServer::add(std::shared_ptr<player::ByteSource> source) {
    const platform::Lock lock(mutex_);
    const uint32_t id = next_id_++;
    films_[id] = std::make_shared<Film>(std::move(source));
    return address() + "/stream/" + std::to_string(id);
}

void LocalServer::remove(const std::string& address) {
    uint64_t id = 0;
    if (!number(address.substr(address.rfind('/') + 1), id)) return;
    const platform::Lock lock(mutex_);
    const auto at = films_.find(static_cast<uint32_t>(id));
    if (at == films_.end()) return;
    at->second->removed = true;
    at->second->source->cancel();
    films_.erase(at);
}

LocalServer::Stats LocalServer::stats() const {
    const platform::Lock lock(mutex_);
    Stats s;
    for (const auto& c : connections_) s.connections += !c.done;
    s.requests = requests_;
    s.refused = refused_;
    s.sent = sent_;
    return s;
}

void LocalServer::drop_finished() {
    connections_.remove_if([](const Connection& c) { return c.done.load(); });
}

void LocalServer::accept_all() {
    while (!stopping_) {
        const int socket = accept_from(listener_);
        if (stopping_) {
            if (socket >= 0) close_socket(socket);
            return;
        }
        if (socket < 0) {  // too many are open, for example
            ++refused_;
            platform::sleep_us(20 * 1000);
            continue;
        }
        const platform::Lock lock(mutex_);
        drop_finished();
        if (connections_.size() >= kMostConnections) {
            ++refused_;
            close_socket(socket);
            continue;
        }
        Connection& c = connections_.emplace_back();
        c.socket = socket;
        const bool started = c.thread.start("server client", 128 * 1024, [this, &c, socket] {
            serve(socket);
            const platform::Lock closing(mutex_);
            close_socket(socket);
            c.socket = -1;
            c.done = true;
        });
        if (!started) {
            ++refused_;
            close_socket(socket);
            connections_.pop_back();
        }
    }
}

void LocalServer::serve(int socket) {
    std::string text;
    char chunk[2048];
    while (!stopping_) {
        const size_t end = text.find("\r\n\r\n");
        if (end == std::string::npos) {
            if (text.size() > kMostHead) {
                send_text(socket, {"GET", "", "", false}, "431 Request Header Fields Too Large", "{}");
                return;
            }
            const int64_t got = receive(socket, chunk, sizeof chunk);
            if (got <= 0) return;
            text.append(chunk, static_cast<size_t>(got));
            continue;
        }
        Request request;
        ++requests_;
        if (!parse_request(text.substr(0, end + 4), request)) {
            send_text(socket, {"GET", "", "", false}, "400 Bad Request", "{}");
            return;
        }
        text.erase(0, end + 4);
        if (!answer(socket, request) || !request.keep) return;
    }
}

std::shared_ptr<LocalServer::Film> LocalServer::film(const std::string& path, const char* folder) {
    const std::string start = folder;
    uint64_t id = 0;
    if (path.compare(0, start.size(), start) != 0 || !number(path.substr(start.size()), id) || id > UINT32_MAX) return nullptr;
    const platform::Lock lock(mutex_);
    const auto at = films_.find(static_cast<uint32_t>(id));
    return at == films_.end() ? nullptr : at->second;
}

bool LocalServer::answer(int socket, const Request& request) {
    if (request.method != "GET" && request.method != "HEAD") {
        Request last = request;
        last.keep = false;
        send_text(socket, last, "405 Method Not Allowed", "{}");
        return false;
    }
    if (request.path == "/health") {
        const Stats s = stats();
        size_t streams = 0;
        {
            const platform::Lock lock(mutex_);
            streams = films_.size();
        }
        return send_text(socket, request, "200 OK", "{\"streams\":" + std::to_string(streams) + ",\"connections\":" +
                         std::to_string(s.connections) + ",\"requests\":" + std::to_string(s.requests) + "}");
    }
    if (const auto f = film(request.path, "/status/"))
        return send_text(socket, request, "200 OK", "{\"size\":" + std::to_string(f->source->size()) + ",\"sent\":" +
                         std::to_string(f->sent) + ",\"requests\":" + std::to_string(f->requests) + "}");
    if (const auto f = film(request.path, "/stream/")) return send_film(socket, request, *f);
    return send_text(socket, request, "404 Not Found", "{}");
}

bool LocalServer::send_text(int socket, const Request& request, const char* status, const std::string& body) {
    const std::string all = head(status, "application/json", body.size(), "", request.keep) + (request.method == "HEAD" ? "" : body);
    return send_all(socket, all.data(), all.size());
}

bool LocalServer::send_film(int socket, const Request& request, Film& film) {
    ++film.requests;
    const uint64_t size = film.source->size();
    uint64_t first = 0, last = 0;
    const Range range = parse_range(request.range, size, first, last);
    if (range == Range::Impossible) {
        const std::string all = head("416 Range Not Satisfiable", "application/json", 0, "Content-Range: bytes */" + std::to_string(size) + "\r\n", request.keep);
        return send_all(socket, all.data(), all.size());
    }
    std::string more = "Accept-Ranges: bytes\r\n";
    if (range == Range::Part)
        more += "Content-Range: bytes " + std::to_string(first) + "-" + std::to_string(last) + "/" + std::to_string(size) + "\r\n";
    uint64_t left = size ? last - first + 1 : 0;
    const std::string start = head(range == Range::Part ? "206 Partial Content" : "200 OK", "application/octet-stream", left, more, request.keep);
    if (request.method == "HEAD") left = 0;

    // The first bytes go out together with the head: two small packets would wait for each other.
    std::vector<uint8_t> piece(start.begin(), start.end());
    size_t used = piece.size();
    piece.resize(used + static_cast<size_t>(std::min<uint64_t>(left, kPiece)));
    while (left > 0) {
        const auto want = static_cast<uint32_t>(std::min<uint64_t>(left, piece.size() - used));
        if (film.removed) return false;
        const int32_t got = film.source->read_soon(first, piece.data() + used, want, kPatienceMs);
        if (got <= 0 || film.removed) return false;  // the length was promised: only closing tells
        if (!send_all(socket, piece.data(), used + static_cast<size_t>(got))) return false;
        used = 0;
        first += static_cast<uint32_t>(got);
        left -= static_cast<uint32_t>(got);
        film.sent += static_cast<uint32_t>(got);
        sent_ += static_cast<uint32_t>(got);
    }
    return used == 0 || send_all(socket, piece.data(), used);
}

bool LocalServer::send_all(int socket, const void* data, size_t size) {
    const char* at = static_cast<const char*>(data);
    while (size > 0) {
        if (stopping_) return false;
        const int64_t sent = send_some(socket, at, size);
        if (sent <= 0) return false;
        at += sent;
        size -= static_cast<size_t>(sent);
    }
    return true;
}

}  // namespace server
