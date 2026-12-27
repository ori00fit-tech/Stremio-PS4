#include "server/socket.h"

#include <signal.h>

#ifdef PS4
#include <orbis/Net.h>

#include "network/net_address.h"
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#endif

namespace server {

#ifdef PS4
namespace {
// Not in the SDK. The values are those of FreeBSD and of libSceNet.
constexpr int kSocketLevel = 0xFFFF, kNoSigpipe = 0x0800, kNonBlocking = 0x1200;
constexpr uint32_t kWouldBlock = 0x80410123;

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
void shut_down(int socket) { ::shutdown(socket, SHUT_RDWR); }
void close_socket(int socket) { ::close(socket); }
#endif

}  // namespace server
