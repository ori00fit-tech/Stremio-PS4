#include "network/timing_ps4.h"

#include <orbis/Net.h>
#include <orbis/libkernel.h>

#include <vector>

#include "network/net_address.h"

namespace network {
namespace {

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
    Ipv4Address to = {};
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

namespace {
struct Download {
    HttpClient* client;
    const std::string* url;
    std::vector<uint8_t> data;
    uint32_t received = 0;
    bool ok = false;
};

void* download(void* argument) {
    auto* d = static_cast<Download*>(argument);
    RangeConnection connection(*d->client);
    uint64_t total = 0;
    d->ok = connection.open(*d->url).ok &&
            connection.get(0, d->data.size() - 1, d->data.data(), d->received, total).ok;
    return nullptr;
}
}  // namespace

Speed measure_speed(HttpClient& client, const std::string& url, int connections) {
    constexpr int kMax = 4;
    Speed speed;
    if (client.init() < 0 || connections > kMax) {
        speed.failures = connections;
        return speed;
    }
    Download downloads[kMax];
    OrbisPthread threads[kMax] = {};
    OrbisPthreadAttr attributes;
    scePthreadAttrInit(&attributes);
    scePthreadAttrSetstacksize(&attributes, 512 * 1024);  // libSceHttp needs more than the default
    for (int i = 0; i < connections; ++i) {
        downloads[i].client = &client;
        downloads[i].url = &url;
        downloads[i].data.resize(4 * 1024 * 1024);
    }
    const uint64_t start = sceKernelGetProcessTime();
    bool started[kMax] = {};
    for (int i = 0; i < connections; ++i)
        started[i] = scePthreadCreate(&threads[i], &attributes, download, &downloads[i], "download") >= 0;
    for (int i = 0; i < connections; ++i) {
        if (started[i]) scePthreadJoin(threads[i], nullptr);
        speed.bytes += downloads[i].received;
        speed.failures += !downloads[i].ok;
    }
    speed.milliseconds = static_cast<uint32_t>((sceKernelGetProcessTime() - start) / 1000);
    scePthreadAttrDestroy(&attributes);
    return speed;
}

}  // namespace network
