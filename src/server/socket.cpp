#include "server/socket.h"

#include <signal.h>

#ifdef PS4
#include <orbis/Net.h>

#include "network/net_address.h"
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#endif

namespace server {
namespace {
// "1.2.3.4"
bool parse_address(const std::string& text, uint32_t& address) {
    address = 0;
    int parts = 1, digits = 0;
    uint32_t part = 0;
    for (const char c : text) {
        if (c == '.') {
            if (digits == 0 || ++parts > 4) return false;
            address = address << 8 | part;
            part = 0;
            digits = 0;
        } else if (c >= '0' && c <= '9' && ++digits <= 3) {
            part = part * 10 + static_cast<uint32_t>(c - '0');
            if (part > 255) return false;
        } else {
            return false;
        }
    }
    address = address << 8 | part;
    return parts == 4 && digits > 0;
}
}  // namespace

#ifdef PS4
namespace {
// Not in the SDK. The values are those of FreeBSD and of libSceNet.
constexpr int kSocketLevel = 0xFFFF, kNoSigpipe = 0x0800, kNonBlocking = 0x1200;
constexpr uint32_t kWouldBlock = 0x80410123, kInProgress = 0x80410124, kAlready = 0x80410125, kNotConnected = 0x80410139;

network::Ipv4Address make_address(uint32_t address, uint16_t port) {
    network::Ipv4Address a = {};
    a.length = sizeof a;
    a.family = ORBIS_NET_AF_INET;
    a.port = sceNetHtons(port);
    a.address = sceNetHtonl(address);
    return a;
}
}  // namespace

int prepare_sockets() {
    struct sigaction ignore = {};
    ignore.sa_handler = SIG_IGN;
    return sigaction(SIGPIPE, &ignore, nullptr);
}

int open_socket(bool stream) {
    const int s = sceNetSocket("local server", ORBIS_NET_AF_INET, stream ? ORBIS_NET_SOCK_STREAM : ORBIS_NET_SOCK_DGRAM, 0);
    const int on = 1;
    if (s >= 0) sceNetSetsockopt(s, kSocketLevel, kNoSigpipe, &on, sizeof on);  // refused is fine, see above
    return s;
}

int bind_to(int socket, uint32_t address, uint16_t port) {
    const auto a = make_address(address, port);
    return sceNetBind(socket, reinterpret_cast<const OrbisNetSockaddr*>(&a), sizeof a);
}

int listen_on(int socket, int waiting) { return sceNetListen(socket, waiting); }

int accept_from(int socket) {
    network::Ipv4Address from = {};
    OrbisNetSocklen_t length = sizeof from;
    return sceNetAccept(socket, reinterpret_cast<OrbisNetSockaddr*>(&from), &length);
}

int connect_to(int socket, uint32_t address, uint16_t port) {
    const auto a = make_address(address, port);
    return sceNetConnect(socket, reinterpret_cast<const OrbisNetSockaddr*>(&a), sizeof a);
}

int own_address(int socket, uint32_t& address, uint16_t& port) {
    network::Ipv4Address a = {};
    OrbisNetSocklen_t length = sizeof a;
    const int rc = sceNetGetsockname(socket, reinterpret_cast<OrbisNetSockaddr*>(&a), &length);
    address = sceNetHtonl(a.address);  // turns it either way
    port = sceNetHtons(a.port);
    return rc;
}

int64_t receive(int socket, void* out, size_t size) { return sceNetRecv(socket, out, size, 0); }
int64_t send_some(int socket, const void* data, size_t size) { return sceNetSend(socket, data, size, 0); }

int do_not_wait(int socket) {
    const int on = 1;
    return sceNetSetsockopt(socket, kSocketLevel, kNonBlocking, &on, sizeof on);
}
bool would_wait(int64_t error) { return static_cast<uint32_t>(error) == kWouldBlock; }
bool still_connecting(int64_t error) {
    const auto e = static_cast<uint32_t>(error);
    return e == kWouldBlock || e == kInProgress || e == kAlready || e == kNotConnected;
}

int64_t receive_from(int socket, void* out, size_t size, uint32_t& address, uint16_t& port) {
    network::Ipv4Address a = {};
    OrbisNetSocklen_t length = sizeof a;
    const int64_t n = sceNetRecvfrom(socket, out, size, 0, reinterpret_cast<OrbisNetSockaddr*>(&a), &length);
    address = sceNetHtonl(a.address);
    port = sceNetHtons(a.port);
    return n;
}

int64_t send_to(int socket, const void* data, size_t size, uint32_t address, uint16_t port) {
    const auto a = make_address(address, port);
    return sceNetSendto(socket, data, size, 0, reinterpret_cast<const OrbisNetSockaddr*>(&a), sizeof a);
}

bool resolve(const std::string& host, uint32_t& address) {
    if (parse_address(host, address)) return true;
    const int pool = sceNetPoolCreate("resolver", 16 * 1024, 0);
    if (pool < 0) return false;
    OrbisNetInAddr found = {};
    const int resolver = sceNetResolverCreate("resolver", pool, 0);
    const bool ok = resolver >= 0 && sceNetResolverStartNtoa(resolver, host.c_str(), &found, 1000 * 1000, 2, 0) >= 0;
    if (resolver >= 0) sceNetResolverDestroy(resolver);
    sceNetPoolDestroy(pool);
    address = sceNetHtonl(found.s_addr);
    return ok;
}

void shut_down(int socket) {
    sceNetShutdown(socket, 2);
    sceNetSocketAbort(socket, 0);
}
void close_socket(int socket) { sceNetSocketClose(socket); }

#else
namespace {
sockaddr_in make_address(uint32_t address, uint16_t port) {
    sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    a.sin_addr.s_addr = htonl(address);
    return a;
}
template <typename T>
T result(T rc) {
    return rc < 0 ? static_cast<T>(-errno) : rc;
}
}  // namespace

int prepare_sockets() { return signal(SIGPIPE, SIG_IGN) == SIG_ERR ? -errno : 0; }
int open_socket(bool stream) { return result(::socket(AF_INET, stream ? SOCK_STREAM : SOCK_DGRAM, 0)); }
int bind_to(int socket, uint32_t address, uint16_t port) {
    const auto a = make_address(address, port);
    return result(::bind(socket, reinterpret_cast<const sockaddr*>(&a), sizeof a));
}
int listen_on(int socket, int waiting) { return result(::listen(socket, waiting)); }
int accept_from(int socket) { return result(::accept(socket, nullptr, nullptr)); }
int connect_to(int socket, uint32_t address, uint16_t port) {
    const auto a = make_address(address, port);
    return result(::connect(socket, reinterpret_cast<const sockaddr*>(&a), sizeof a));
}
int own_address(int socket, uint32_t& address, uint16_t& port) {
    sockaddr_in a = {};
    socklen_t length = sizeof a;
    const int rc = result(::getsockname(socket, reinterpret_cast<sockaddr*>(&a), &length));
    address = ntohl(a.sin_addr.s_addr);
    port = ntohs(a.sin_port);
    return rc;
}
int64_t receive(int socket, void* out, size_t size) { return result(::recv(socket, out, size, 0)); }
int64_t send_some(int socket, const void* data, size_t size) { return result(::send(socket, data, size, 0)); }
int do_not_wait(int socket) { return result(::fcntl(socket, F_SETFL, O_NONBLOCK)); }
bool would_wait(int64_t error) { return error == -EWOULDBLOCK; }
bool still_connecting(int64_t error) { return error == -EWOULDBLOCK || error == -EINPROGRESS || error == -EALREADY || error == -ENOTCONN; }
int64_t receive_from(int socket, void* out, size_t size, uint32_t& address, uint16_t& port) {
    sockaddr_in a = {};
    socklen_t length = sizeof a;
    const int64_t n = result(::recvfrom(socket, out, size, 0, reinterpret_cast<sockaddr*>(&a), &length));
    address = ntohl(a.sin_addr.s_addr);
    port = ntohs(a.sin_port);
    return n;
}
int64_t send_to(int socket, const void* data, size_t size, uint32_t address, uint16_t port) {
    const auto a = make_address(address, port);
    return result(::sendto(socket, data, size, 0, reinterpret_cast<const sockaddr*>(&a), sizeof a));
}
bool resolve(const std::string& host, uint32_t& address) {
    if (parse_address(host, address)) return true;
    addrinfo wanted = {}, *found = nullptr;
    wanted.ai_family = AF_INET;
    if (::getaddrinfo(host.c_str(), nullptr, &wanted, &found) != 0 || !found) return false;
    address = ntohl(reinterpret_cast<const sockaddr_in*>(found->ai_addr)->sin_addr.s_addr);
    ::freeaddrinfo(found);
    return true;
}
void shut_down(int socket) { ::shutdown(socket, SHUT_RDWR); }
void close_socket(int socket) { ::close(socket); }
#endif

}  // namespace server
