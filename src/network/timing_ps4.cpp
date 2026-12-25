#include "network/timing_ps4.h"

#include <orbis/Net.h>
#include <orbis/libkernel.h>

namespace network {
namespace {

// The SDK has no IPv4 address structure. FreeBSD layout plus a virtual port.
struct Address {
    uint8_t length, family;
    uint16_t port;
    uint32_t address;
    uint16_t virtual_port;
    uint8_t zero[6];
};
static_assert(sizeof(Address) == 16);

constexpr int kTimeoutUs = 15 * 1000 * 1000, kRetries = 1;

template <typename F>
int timed(uint32_t& ms, F f) {
    const uint64_t start = sceKernelGetProcessTime();
    const int rc = f();
    ms = static_cast<uint32_t>((sceKernelGetProcessTime() - start) / 1000);
    return rc;
}

}  // namespace

HostTiming measure_host(const char* host) {
    HostTiming t;
    const auto fail = [&](const char* step, int error) {
        if (!t.failed_step) {
            t.failed_step = step;
            t.error = error;
        }
    };
    OrbisNetInAddr address = {};
    const int pool = sceNetPoolCreate("dns timing", 64 * 1024, 0);
    if (pool < 0) {
        fail("sceNetPoolCreate", pool);
        return t;
    }
    for (uint32_t* ms : {&t.dns_ms, &t.dns_again_ms}) {
        const int resolver = sceNetResolverCreate("dns timing", pool, 0);
        if (resolver < 0) {
            fail("sceNetResolverCreate", resolver);
            break;
        }
        const int rc = timed(*ms, [&] {
            return sceNetResolverStartNtoa(resolver, host, &address, kTimeoutUs, kRetries, 0);
        });
        if (rc < 0) fail("DNS", rc);
        sceNetResolverDestroy(resolver);
    }
    sceNetPoolDestroy(pool);
    if (t.failed_step) return t;

    const int s = sceNetSocket("connect timing", ORBIS_NET_AF_INET, ORBIS_NET_SOCK_STREAM, 0);
    if (s < 0) {
        fail("sceNetSocket", s);
        return t;
    }
    Address to = {};
    to.length = sizeof to;
    to.family = ORBIS_NET_AF_INET;
    to.port = sceNetHtons(443);
    to.address = address.s_addr;
    const int rc = timed(t.connect_ms, [&] {
        return sceNetConnect(s, reinterpret_cast<const OrbisNetSockaddr*>(&to), sizeof to);
    });
    if (rc < 0) fail("TCP connect", rc);
    sceNetSocketClose(s);
    return t;
}

}  // namespace network
