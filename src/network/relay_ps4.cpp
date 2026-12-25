#include "network/relay_ps4.h"

#include <orbis/Net.h>

#include <algorithm>
#include <cstdio>

#include "app/log.h"
#include "network/net_address.h"
#include "network/relay_http.h"

namespace network {
namespace {

// Missing from the SDK headers.
constexpr int kSolSocket = 0xFFFF, kNonBlocking = 0x1200;
constexpr int kWouldBlock = static_cast<int>(0x80410123);

constexpr uint32_t kBlock = 256 * 1024;
constexpr size_t kMaxHead = 8 * 1024, kStack = 512 * 1024;
constexpr uint32_t kPollUs = 2000;

// Every socket is polled, so that stop() never waits for a client.
bool set_non_blocking(int socket) {
    const int on = 1;
    return sceNetSetsockopt(socket, kSolSocket, kNonBlocking, &on, sizeof on) >= 0;
}

}  // namespace

int Relay::start() {
    const auto fail = [&](const char* step, int code) {
        stop();
        step_ = step;
        app::logf("relay: %s failed 0x%08X", step, static_cast<unsigned>(code));
        return code < 0 ? code : -1;
    };
    int rc = client_.init();
    if (rc < 0) return fail(client_.failed_step(), rc);
    listener_ = sceNetSocket("relay", ORBIS_NET_AF_INET, ORBIS_NET_SOCK_STREAM, 0);
    if (listener_ < 0) return fail("sceNetSocket", listener_);
    Ipv4Address local = {};
    local.length = sizeof local;
    local.family = ORBIS_NET_AF_INET;
    local.address = sceNetHtonl(0x7F000001);  // port 0: any free one
    rc = sceNetBind(listener_, reinterpret_cast<const OrbisNetSockaddr*>(&local), sizeof local);
    if (rc < 0) return fail("sceNetBind", rc);
    OrbisNetSocklen_t size = sizeof local;
    rc = sceNetGetsockname(listener_, reinterpret_cast<OrbisNetSockaddr*>(&local), &size);
    if (rc < 0) return fail("sceNetGetsockname", rc);
    port_ = sceNetNtohs(local.port);
    if (!set_non_blocking(listener_)) return fail("sceNetSetsockopt", -1);
    rc = sceNetListen(listener_, 8);
    if (rc < 0) return fail("sceNetListen", rc);

    OrbisPthreadAttr attributes;
    scePthreadAttrInit(&attributes);
    scePthreadAttrSetstacksize(&attributes, kStack);
    for (; running_ < kWorkers; ++running_) {
        auto& worker = workers_[running_];
        worker = std::make_unique<Worker>(client_);
        worker->relay = this;
        worker->block.resize(kBlock);
        rc = scePthreadCreate(&threads_[running_], &attributes, thread_main, worker.get(), "relay");
        if (rc < 0) break;
    }
    scePthreadAttrDestroy(&attributes);
    if (running_ < kWorkers) return fail("scePthreadCreate", rc);
    app::logf("relay: %s serves %s", address().c_str(), base_.c_str());
    return 0;
}

void Relay::stop() {
    stop_ = true;
    for (int i = 0; i < running_; ++i) workers_[i]->upstream.abort();
    for (int i = 0; i < running_; ++i) scePthreadJoin(threads_[i], nullptr);
    running_ = 0;
    if (listener_ >= 0) sceNetSocketClose(listener_);
    listener_ = -1;
}

std::string Relay::address() const {
    return "http://127.0.0.1:" + std::to_string(port_) + "/";
}

Relay::Stats Relay::stats() const {
    return {connections_, requests_, failures_, bytes_, last_status_, last_error_};
}

void* Relay::thread_main(void* worker) {
    auto* w = static_cast<Worker*>(worker);
    w->relay->run(*w);
    return nullptr;
}

void Relay::run(Worker& worker) {
    while (!stop_) {
        const int socket = sceNetAccept(listener_, nullptr, nullptr);
        if (socket < 0) {
            if (socket != kWouldBlock) last_error_ = socket;
            sceKernelUsleep(kPollUs);
            continue;
        }
        ++connections_;
        if (set_non_blocking(socket)) serve(worker, socket);
        sceNetSocketClose(socket);
    }
}

void Relay::serve(Worker& worker, int socket) {
    std::string buffer;
    bool keep = true;
    while (keep && !stop_) {
        size_t end;
        while ((end = buffer.find("\r\n\r\n")) == std::string::npos) {
            char chunk[1024];
            const int n = sceNetRecv(socket, chunk, sizeof chunk, 0);
            if (n == kWouldBlock && !stop_) {
                sceKernelUsleep(kPollUs);
                continue;
            }
            if (n <= 0 || buffer.size() > kMaxHead) return;
            buffer.append(chunk, static_cast<size_t>(n));
        }
        const std::string head = buffer.substr(0, end + 4);
        buffer.erase(0, end + 4);
        if (!answer(worker, socket, head, keep)) return;
    }
}

bool Relay::answer(Worker& worker, int socket, const std::string& head, bool& keep) {
    const uint32_t index = ++requests_;
    const auto refuse = [&](const char* status) {
        ++failures_;
        const std::string text = std::string("HTTP/1.1 ") + status +
                                 "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        send_all(socket, text.data(), text.size());
        return false;
    };
    if (index <= 3)  // enough to learn how the library asks
        app::logf("relay: request %u: %s", index, head.substr(0, 400).c_str());
    RelayRequest request;
    if (!parse_relay_request(head, request)) return refuse("400 Bad Request");
    keep = !request.close;

    const std::string url = base_ + request.path;
    if (url != worker.url) {
        if (!worker.upstream.open(url).ok) return refuse("502 Bad Gateway");
        worker.url = url;
    }
    uint32_t received = 0;
    uint64_t total = 0;
    uint64_t at = request.first;
    const auto block_end = [&] { return std::min<uint64_t>(request.last, at + kBlock - 1); };
    if (!fetch(worker, at, block_end(), received, total)) return refuse("502 Bad Gateway");
    int status = 0;
    const std::string answer = relay_response_head(request, total, status);
    if (!send_all(socket, answer.data(), answer.size())) return false;
    if (request.head || status == 416) return true;
    while (true) {
        if (!send_all(socket, worker.block.data(), received)) return false;
        bytes_ += received;
        at += received;
        if (at > request.last) return true;
        if (!fetch(worker, at, block_end(), received, total)) {
            ++failures_;
            return false;  // the client sees a short answer and may ask again
        }
    }
}

bool Relay::fetch(Worker& worker, uint64_t first, uint64_t last, uint32_t& received,
                  uint64_t& total) {
    for (int attempt = 0; attempt < 3 && !stop_; ++attempt) {
        const HttpResult r = worker.upstream.get(first, last, worker.block.data(), received, total);
        const uint64_t end = std::min(last + 1, total);
        if (r.ok && received > 0 && first + received == end) return true;
        last_status_ = r.status;
        last_error_ = r.error;
        if (stop_) break;
        app::logf("relay: %s at %lu: %s, HTTP %d, 0x%08X, TLS 0x%08X/0x%X", worker.url.c_str(), first,
                  r.step, r.status, static_cast<unsigned>(r.error), static_cast<unsigned>(r.ssl_error),
                  r.ssl_detail);
        if (r.status >= 400) break;  // asking again will not help
        worker.upstream.open(worker.url);
    }
    return false;
}

bool Relay::send_all(int socket, const void* data, size_t size) {
    const auto* at = static_cast<const uint8_t*>(data);
    while (size > 0 && !stop_) {
        const int n = sceNetSend(socket, at, size, 0);
        if (n == kWouldBlock) {
            sceKernelUsleep(kPollUs);
            continue;
        }
        if (n <= 0) return false;
        at += n;
        size -= static_cast<size_t>(n);
    }
    return size == 0;
}

}  // namespace network
