// The few socket calls the local server needs, on the console and in tests on a computer.
// All of them wait. Another thread ends the waiting with shut_down().
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace server {

constexpr uint32_t kLoopback = 0x7F000001;  // 127.0.0.1, addresses are in host byte order here

// Numbers below 0 are errors: on the console those of libSceNet, elsewhere -errno.
// Has to come before the others. A peer that hangs up must not end the application.
int prepare_sockets();
int open_socket(bool stream);
int bind_to(int socket, uint32_t address, uint16_t port);  // port 0: any free one
int listen_on(int socket, int waiting);
int accept_from(int socket);
int connect_to(int socket, uint32_t address, uint16_t port);
int own_address(int socket, uint32_t& address, uint16_t& port);
int64_t receive(int socket, void* out, size_t size);        // 0: the other side is done
int64_t send_some(int socket, const void* data, size_t size);
int do_not_wait(int socket);  // from now on calls return would_wait() instead
bool would_wait(int64_t error);
// After do_not_wait(): connect_to() has begun, or sending came too early.
bool still_connecting(int64_t error);
int64_t receive_from(int socket, void* out, size_t size, uint32_t& address, uint16_t& port);
int64_t send_to(int socket, const void* data, size_t size, uint32_t address, uint16_t port);
// The IPv4 address of a name or of numbers. Takes some seconds when nobody answers.
bool resolve(const std::string& host, uint32_t& address);
void shut_down(int socket);
void close_socket(int socket);

}  // namespace server
