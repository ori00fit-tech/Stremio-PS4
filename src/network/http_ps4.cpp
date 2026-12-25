#include "network/http_ps4.h"

#include <orbis/Http.h>
#include <orbis/Net.h>
#include <orbis/Ssl.h>
#include <orbis/Sysmodule.h>
#include <orbis/libkernel.h>

#include <vector>

// The SDK declares these without parameters.
extern "C" int32_t http_set_recv_timeout(int32_t id, uint32_t usec)
    __asm__("sceHttpSetRecvTimeOut");
extern "C" int32_t https_get_ssl_error(int32_t id, int32_t* error, uint32_t* detail)
    __asm__("sceHttpsGetSslError");
extern "C" int32_t https_enable_option(int32_t id, uint32_t flags)
    __asm__("sceHttpsEnableOption");

namespace network {
namespace {
constexpr uint32_t kSecond = 1000 * 1000;

// Certificate checks: verify the server, host name, end date, start date, known
// CA. The library's own default is believed to leave out the two dates, so all
// are requested explicitly. Values from shadPS4's http.h.
constexpr uint32_t kCertificateChecks = 0x01 | 0x04 | 0x08 | 0x10 | 0x20;

// Deletes a libSceHttp object at end of scope. Pass a lambda, not the library
// function itself: libSceHttp is loaded at run time, so taking its address would
// create a relocation the loader cannot resolve when the app starts.
class Handle {
public:
    Handle(int id, int32_t (*destroy)(int32_t)) : id_(id), destroy_(destroy) {}
    ~Handle() { if (id_ >= 0) destroy_(id_); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    int id() const { return id_; }

private:
    int id_;
    int32_t (*destroy_)(int32_t);
};
}  // namespace

int HttpClient::init() {
    if (context_ >= 0) return 0;
    const struct { const char* name; OrbisSysModuleInternal id; } modules[] = {
        {"load libSceNet", ORBIS_SYSMODULE_INTERNAL_NET},
        {"load libSceSsl", ORBIS_SYSMODULE_INTERNAL_SSL},
        {"load libSceHttp", ORBIS_SYSMODULE_INTERNAL_HTTP},
    };
    for (const auto& module : modules) {
        step_ = module.name;
        const int rc = static_cast<int>(sceSysmoduleLoadModuleInternal(module.id));
        if (rc < 0) return rc;
    }
    sceNetInit();  // fails harmlessly when already initialised

    step_ = "sceNetPoolCreate";
    const int pool = sceNetPoolCreate("stremio-http", 256 * 1024, 0);
    if (pool < 0) return pool;
    step_ = "sceSslInit";
    const int ssl = sceSslInit(512 * 1024);
    if (ssl < 0) return ssl;
    step_ = "sceHttpInit";
    const int http = sceHttpInit(pool, ssl, 512 * 1024);
    if (http < 0) return http;
    context_ = http;
    step_ = "";
    return 0;
}

HttpResult HttpClient::get(const std::string& url, size_t max_bytes) {
    HttpResult result;
    const uint64_t start = sceKernelGetProcessTime();
    const auto fail = [&](const char* step, int error) {
        result.step = step;
        result.error = error;
        result.milliseconds = static_cast<uint32_t>((sceKernelGetProcessTime() - start) / 1000);
        return result;
    };

    int rc = init();
    if (rc < 0) return fail(step_, rc);

    const Handle settings(sceHttpCreateTemplate(context_, "StremioPS4/0.1",
                                                ORBIS_HTTP_VERSION_1_1, 1),
                          [](int32_t id) { return sceHttpDeleteTemplate(id); });
    if (settings.id() < 0) return fail("sceHttpCreateTemplate", settings.id());
    // Never connect with weaker checks than requested.
    rc = https_enable_option(settings.id(), kCertificateChecks);
    if (rc < 0) return fail("sceHttpsEnableOption", rc);
    sceHttpSetResolveTimeOut(settings.id(), 10 * kSecond);
    sceHttpSetConnectTimeOut(settings.id(), 10 * kSecond);
    sceHttpSetSendTimeOut(settings.id(), 10 * kSecond);
    http_set_recv_timeout(settings.id(), 15 * kSecond);

    const Handle connection(sceHttpCreateConnectionWithURL(settings.id(), url.c_str(), true),
                            [](int32_t id) { return sceHttpDeleteConnection(id); });
    if (connection.id() < 0) return fail("sceHttpCreateConnectionWithURL", connection.id());
    const Handle request(
        sceHttpCreateRequestWithURL(connection.id(), ORBIS_METHOD_GET, url.c_str(), 0),
        [](int32_t id) { return sceHttpDeleteRequest(id); });
    if (request.id() < 0) return fail("sceHttpCreateRequestWithURL", request.id());

    rc = sceHttpSendRequest(request.id(), nullptr, 0);
    if (rc < 0) {
        https_get_ssl_error(request.id(), &result.ssl_error, &result.ssl_detail);
        sceHttpGetLastErrno(request.id(), &result.net_error);
        return fail("sceHttpSendRequest", rc);
    }
    rc = sceHttpGetStatusCode(request.id(), &result.status);
    if (rc < 0) return fail("sceHttpGetStatusCode", rc);

    std::vector<char> chunk(64 * 1024);
    for (;;) {
        rc = sceHttpReadData(request.id(), chunk.data(), static_cast<uint32_t>(chunk.size()));
        if (rc < 0) return fail("sceHttpReadData", rc);
        if (rc == 0) break;
        if (result.body.size() + static_cast<size_t>(rc) > max_bytes)
            return fail("response too large", 0);
        result.body.append(chunk.data(), static_cast<size_t>(rc));
    }
    result.ok = true;
    result.milliseconds = static_cast<uint32_t>((sceKernelGetProcessTime() - start) / 1000);
    return result;
}

}  // namespace network
