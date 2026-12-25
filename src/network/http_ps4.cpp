#include "network/http_ps4.h"

#include <orbis/Http.h>
#include <orbis/Net.h>
#include <orbis/Ssl.h>
#include <orbis/Sysmodule.h>
#include <orbis/libkernel.h>

#include <cstdio>
#include <initializer_list>
#include <vector>

#include "app/log.h"
#include "network/block_cache.h"
#include "network/web.h"

// The SDK declares these without parameters.
extern "C" int32_t http_set_recv_timeout(int32_t id, uint32_t usec)
    __asm__("sceHttpSetRecvTimeOut");
extern "C" int32_t http_set_resolve_retry(int32_t id, int32_t retries)
    __asm__("sceHttpSetResolveRetry");
extern "C" int32_t http_set_auto_redirect(int32_t id, int32_t enable)
    __asm__("sceHttpSetAutoRedirect");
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
    const platform::Lock lock(mutex_);
    if (context_ >= 0) return 0;
    const struct { const char* name; OrbisSysModuleInternal id; } modules[] = {
        {"load libSceNet", ORBIS_SYSMODULE_INTERNAL_NET},
        {"load libSceSsl", ORBIS_SYSMODULE_INTERNAL_SSL},
        {"load libSceHttp", ORBIS_SYSMODULE_INTERNAL_HTTP},
    };
    for (const auto& module : modules) {
        step_ = module.name;
        const uint64_t start = sceKernelGetProcessTime();
        const int rc = static_cast<int>(sceSysmoduleLoadModuleInternal(module.id));
        app::logf("http: %s -> 0x%08X, %lu ms", step_, static_cast<unsigned>(rc),
                  (sceKernelGetProcessTime() - start) / 1000);
        if (rc < 0) return rc;
    }
    sceNetInit();  // fails harmlessly when already initialised

    step_ = "sceNetPoolCreate";
    const uint64_t start = sceKernelGetProcessTime();
    // Up to 22 connections are kept open. The smaller sizes were enough for 8 and are
    // known to be accepted.
    int size = 0;
    const auto first_accepted = [&](std::initializer_list<int> sizes, const auto& create) {
        int id = -1;
        for (const int kilobytes : sizes) {
            size = kilobytes;
            if ((id = create(static_cast<size_t>(kilobytes) * 1024)) >= 0) break;
            app::logf("http: %s with %d KB -> 0x%08X", step_, kilobytes, static_cast<unsigned>(id));
        }
        return id;
    };
    const int pool = first_accepted({2048, 512}, [](size_t n) { return sceNetPoolCreate("stremio-http", static_cast<int>(n), 0); });
    if (pool < 0) return pool;
    step_ = "sceSslInit";
    const int ssl = first_accepted({3072, 1024}, [](size_t n) { return sceSslInit(n); });
    if (ssl < 0) return ssl;
    step_ = "sceHttpInit";
    const int http = first_accepted({3072, 1024}, [&](size_t n) { return sceHttpInit(pool, ssl, n); });
    if (http < 0) return http;
    context_ = http;
    app::logf("http: contexts ready after %lu ms, %d KB for requests", (sceKernelGetProcessTime() - start) / 1000, size);
    step_ = "";
    return 0;
}

int HttpClient::create_template(const char*& step) {
    step = "sceHttpCreateTemplate";
    const int id = sceHttpCreateTemplate(context_, "StremioPS4/" APP_VERSION, ORBIS_HTTP_VERSION_1_1, 1);
    if (id < 0) return id;
    // Never connect with weaker checks than requested.
    step = "sceHttpsEnableOption";
    const int rc = https_enable_option(id, kCertificateChecks);
    if (rc < 0) {
        sceHttpDeleteTemplate(id);
        return rc;
    }
    http_set_auto_redirect(id, 0);  // see redirect_target()
    sceHttpSetResolveTimeOut(id, kResolveTimeoutUs);
    http_set_resolve_retry(id, kResolveRetries);
    sceHttpSetConnectTimeOut(id, 10 * kSecond);
    sceHttpSetSendTimeOut(id, 10 * kSecond);
    http_set_recv_timeout(id, 15 * kSecond);
    return id;
}

std::string response_headers(int request) {
    char* headers = nullptr;
    size_t size = 0;
    if (sceHttpGetAllResponseHeaders(request, &headers, &size) < 0 || !headers) return "";
    return std::string(headers, size);
}

void Canceller::cancel() {
    cancelled_ = true;  // first, so that a request that begins now sees it
    const int id = request_;
    if (id >= 0) sceHttpAbortRequest(id);
}

HttpResult HttpClient::get(const std::string& url, size_t max_bytes, Canceller* canceller) {
    HttpResult result;
    const uint64_t start = sceKernelGetProcessTime();
    const auto fail = [&](const char* step, int error) {
        if (canceller) canceller->end();
        result.step = step;
        result.error = error;
        result.milliseconds = static_cast<uint32_t>((sceKernelGetProcessTime() - start) / 1000);
        return result;
    };

    int rc = init();
    if (rc < 0) return fail(step_, rc);

    const char* step = "";
    const Handle settings(create_template(step),
                          [](int32_t id) { return sceHttpDeleteTemplate(id); });
    if (settings.id() < 0) return fail(step, settings.id());

    const Handle connection(sceHttpCreateConnectionWithURL(settings.id(), url.c_str(), true),
                            [](int32_t id) { return sceHttpDeleteConnection(id); });
    if (connection.id() < 0) return fail("sceHttpCreateConnectionWithURL", connection.id());
    const Handle request(
        sceHttpCreateRequestWithURL(connection.id(), ORBIS_METHOD_GET, url.c_str(), 0),
        [](int32_t id) { return sceHttpDeleteRequest(id); });
    if (request.id() < 0) return fail("sceHttpCreateRequestWithURL", request.id());
    if (canceller && !canceller->begin(request.id())) return fail("cancelled", 0);

    rc = sceHttpSendRequest(request.id(), nullptr, 0);
    if (rc < 0) {
        https_get_ssl_error(request.id(), &result.ssl_error, &result.ssl_detail);
        sceHttpGetLastErrno(request.id(), &result.net_error);
        return fail("sceHttpSendRequest", rc);
    }
    rc = sceHttpGetStatusCode(request.id(), &result.status);
    if (rc < 0) return fail("sceHttpGetStatusCode", rc);
    if (result.status / 100 == 3) result.location = header_value(response_headers(request.id()), "Location");
    result.retry_after = retry_after(response_headers(request.id()));

    std::vector<char> chunk(64 * 1024);
    for (;;) {
        rc = sceHttpReadData(request.id(), chunk.data(), static_cast<uint32_t>(chunk.size()));
        if (rc < 0) return fail("sceHttpReadData", rc);
        if (rc == 0) break;
        if (result.body.size() + static_cast<size_t>(rc) > max_bytes)
            return fail("response too large", 0);
        result.body.append(chunk.data(), static_cast<size_t>(rc));
    }
    if (canceller) canceller->end();
    result.ok = true;
    result.milliseconds = static_cast<uint32_t>((sceKernelGetProcessTime() - start) / 1000);
    return result;
}

HttpResult RangeConnection::open(const std::string& url) {
    HttpResult r;
    // "https://host:port" ends at the third slash.
    const auto server = [](const std::string& u) { return u.substr(0, u.find('/', u.find("//") + 2)); };
    if (connection_ >= 0 && server(url) == server(url_)) {
        url_ = url;
        r.ok = true;
        return r;
    }
    close();
    url_ = url;
    r.error = client_.init();
    r.step = client_.failed_step();
    if (r.error < 0) return r;
    template_ = r.error = client_.create_template(r.step);
    if (template_ < 0) return r;
    connection_ = sceHttpCreateConnectionWithURL(template_, url.c_str(), true);
    r.step = "sceHttpCreateConnectionWithURL";
    r.error = connection_ < 0 ? connection_ : 0;
    r.ok = connection_ >= 0;
    return r;
}

void RangeConnection::close() {
    if (connection_ >= 0) sceHttpDeleteConnection(connection_);
    if (template_ >= 0) sceHttpDeleteTemplate(template_);
    connection_ = template_ = -1;
}

HttpResult RangeConnection::begin(uint64_t first, uint64_t last, uint64_t& total) {
    answer_ = {};
    HttpResult& r = answer_;
    started_ = sceKernelGetProcessTime();
    const auto done = [&](const char* step, int error) {
        r.step = step;
        r.error = error;
        r.milliseconds = static_cast<uint32_t>((sceKernelGetProcessTime() - started_) / 1000);
        return r;
    };
    id_ = sceHttpCreateRequestWithURL(connection_, ORBIS_METHOD_GET, url_.c_str(), 0);
    if (id_ < 0) return done("sceHttpCreateRequestWithURL", id_);
    if (!canceller_.begin(id_)) return done("cancelled", 0);
    char range[64];
    std::snprintf(range, sizeof range, "bytes=%lu-%lu", static_cast<unsigned long>(first),
                  static_cast<unsigned long>(last));
    int rc = sceHttpAddRequestHeader(id_, "Range", range, 0);
    if (rc < 0) return done("sceHttpAddRequestHeader", rc);
    rc = sceHttpSendRequest(id_, nullptr, 0);
    if (rc < 0) {
        https_get_ssl_error(id_, &r.ssl_error, &r.ssl_detail);
        sceHttpGetLastErrno(id_, &r.net_error);
        return done("sceHttpSendRequest", rc);
    }
    rc = sceHttpGetStatusCode(id_, &r.status);
    if (rc < 0) return done("sceHttpGetStatusCode", rc);
    const std::string headers = response_headers(id_);
    if (r.status / 100 == 3) r.location = header_value(headers, "Location");
    r.retry_after = retry_after(headers);
    // 200 would mean the server ignored the range and sends the whole file.
    if (r.status != 206) return done("no partial content", 0);
    ContentRange got;
    if (!parse_content_range(headers.data(), headers.size(), got)) return done("no file size", 0);
    total = got.total;
    if (got.first != first || got.last != std::min(last, total - 1)) return done("another part than asked for", 0);
    r.ok = true;
    return done("", 0);
}

HttpResult RangeConnection::read(uint8_t* out, uint32_t size, uint32_t& received) {
    received = 0;
    HttpResult& r = answer_;
    while (r.ok && received < size) {
        const int rc = sceHttpReadData(id_, out + received, size - received);
        if (rc == 0) break;
        if (rc < 0) {
            r.ok = false;
            r.step = "sceHttpReadData";
            r.error = rc;
        } else {
            received += static_cast<uint32_t>(rc);
        }
    }
    r.milliseconds = static_cast<uint32_t>((sceKernelGetProcessTime() - started_) / 1000);
    return r;
}

void RangeConnection::end() {
    canceller_.end();
    if (id_ >= 0) sceHttpDeleteRequest(id_);
    id_ = -1;
}

HttpResult RangeConnection::get(uint64_t first, uint64_t last, uint8_t* out, uint32_t& received,
                                uint64_t& total) {
    received = 0;
    HttpResult r = begin(first, last, total);
    if (r.ok) r = read(out, static_cast<uint32_t>(last - first + 1), received);
    end();
    return r;
}

ConnectionPool::ConnectionPool(HttpClient& client) : client_(client) {
    scePthreadMutexInit(&mutex_, nullptr, "connections");
}

ConnectionPool::~ConnectionPool() { scePthreadMutexDestroy(&mutex_); }

std::unique_ptr<RangeConnection> ConnectionPool::take() {
    std::unique_ptr<RangeConnection> connection;
    scePthreadMutexLock(&mutex_);
    if (!idle_.empty()) {
        connection = std::move(idle_.back());
        idle_.pop_back();
    }
    scePthreadMutexUnlock(&mutex_);
    return connection ? std::move(connection) : std::make_unique<RangeConnection>(client_);
}

void ConnectionPool::give(std::unique_ptr<RangeConnection> connection) {
    scePthreadMutexLock(&mutex_);
    connection->reset();
    idle_.push_back(std::move(connection));
    scePthreadMutexUnlock(&mutex_);
}

}  // namespace network
