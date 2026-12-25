// IPv4 socket address. The SDK has none: FreeBSD layout plus a virtual port.
#pragma once

#include <cstdint>

namespace network {

struct Ipv4Address {
    uint8_t length, family;
    uint16_t port;     // network byte order
    uint32_t address;  // network byte order
    uint16_t virtual_port;
    uint8_t zero[6];
};
static_assert(sizeof(Ipv4Address) == 16);

}  // namespace network
