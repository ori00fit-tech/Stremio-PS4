// Only GET and POST: stremio-core uses no others.
#include "network/web_ps4.h"

#include <orbis/Http.h>

#include <algorithm>
#include <cstdio>

// The SDK declares these without parameters.
extern "C" int32_t http_accept_gzip(int32_t id, int32_t enable) __asm__("sceHttpSetAcceptEncodingGZIPEnabled");
extern "C" int32_t http_inflate_gzip(int32_t id, int32_t enable) __asm__("sceHttpSetInflateGZIPEnabled");
extern "C" int32_t https_get_ssl_error(int32_t id, int32_t* error, uint32_t* detail) __asm__("sceHttpsGetSslError");

namespace network {
namespace {
constexpr int kRedirects = 5;
}

ConsoleWeb::~ConsoleWeb() {
    for (const Connection& c : connections_) sceHttpDeleteConnection(c.id);
    if (template_ >= 0) sceHttpDeleteTemplate(template_);
}

Reply ConsoleWeb::request(const std::string& method, const std::string& url, const std::string& body,
                          size_t max_bytes) {
    Reply reply;
    std::string at = url;
    for (int hop = 0; hop <= kRedirects; ++hop) {
        HttpResult r = once(method, at, body, max_bytes);
        if (!r.ok) {
            char text[160];
            std::snprintf(text, sizeof text, "%s: %s 0x%08X, TLS 0x%08X/0x%X, net 0x%X", cause_text(r.cause()), r.step,
                          static_cast<unsigned>(r.error), static_cast<unsigned>(r.ssl_error), r.ssl_detail,
                          static_cast<unsigned>(r.net_error));
            reply.error = text;
            return reply;
        }
        const std::string next = method == "GET" && r.status / 100 == 3 ? redirect_target(at, r.location) : "";
        if (next.empty()) {
            reply.status = r.status;
            reply.body = std::move(r.body);
            return reply;
        }
        at = next;
    }
    reply.error = "too many redirects";
    return reply;
}

// One request without redirects, on a connection that is open already if possible.
HttpResult ConsoleWeb::once(const std::string& method, const std::string& url, const std::string& body,
                            size_t max_bytes) {
    HttpResult r;
    if ((r.error = client_.init()) < 0) {
        r.step = client_.failed_step();
        return r;
    }
    if (template_ < 0) {
        template_ = r.error = client_.create_template(r.step);
        if (template_ < 0) return r;
        http_accept_gzip(template_, 1);  // lists shrink to about a quarter
        http_inflate_gzip(template_, 1);
    }
    const std::string server = server_of(url);
    const auto known = std::find_if(connections_.begin(), connections_.end(),
                                    [&](const Connection& c) { return c.server == server; });
    if (known != connections_.end()) {
        std::rotate(known, known + 1, connections_.end());
        // The server may have closed it meanwhile. Only a GET can simply be sent again.
        if (method == "GET") {
            r = send(connections_.back().id, method, url, body, max_bytes);
            if (r.ok || r.status != 0) return r;
        }
        sceHttpDeleteConnection(connections_.back().id);
        connections_.pop_back();
        r = {};
    }
    if (connections_.size() >= kConnections) {
        sceHttpDeleteConnection(connections_.front().id);
        connections_.erase(connections_.begin());
    }
    const int id = sceHttpCreateConnectionWithURL(template_, url.c_str(), true);
    if (id < 0) {
        r.step = "sceHttpCreateConnectionWithURL";
        r.error = id;
        return r;
    }
    connections_.push_back({server, id});
    r = send(id, method, url, body, max_bytes);
    if (!r.ok) {
        sceHttpDeleteConnection(id);
        connections_.pop_back();
    }
    return r;
}

HttpResult ConsoleWeb::send(int connection, const std::string& method, const std::string& url, const std::string& body,
                            size_t max_bytes) {
    HttpResult r;
    const bool get = method == "GET";
    const int id = sceHttpCreateRequestWithURL(connection, get ? ORBIS_METHOD_GET : ORBIS_METHOD_POST, url.c_str(),
                                               get ? 0 : body.size());
    const auto done = [&](const char* step, int error) {
        r.step = step;
        r.error = error;
        canceller_.end();
        if (id >= 0) sceHttpDeleteRequest(id);
        return r;
    };
    if (id < 0) return done("sceHttpCreateRequestWithURL", id);
    if (!canceller_.begin(id)) return done("cancelled", 0);
    int rc = get ? 0 : sceHttpAddRequestHeader(id, "Content-Type", "application/json", 0);
    if (rc >= 0 && !header_.name.empty() && server_of(url) == header_.server) rc = sceHttpAddRequestHeader(id, header_.name.c_str(), header_.value.c_str(), 0);
    if (rc < 0) return done("sceHttpAddRequestHeader", rc);
    rc = sceHttpSendRequest(id, get ? nullptr : body.data(), get ? 0 : body.size());
    if (rc < 0) {
        https_get_ssl_error(id, &r.ssl_error, &r.ssl_detail);
        sceHttpGetLastErrno(id, &r.net_error);
        return done("sceHttpSendRequest", rc);
    }
    rc = sceHttpGetStatusCode(id, &r.status);
    if (rc < 0) return done("sceHttpGetStatusCode", rc);
    if (r.status / 100 == 3) r.location = header_value(response_headers(id), "Location");
    // Also for redirects: what is left unread would end the connection.
    std::string chunk(64 * 1024, '\0');
    while ((rc = sceHttpReadData(id, &chunk[0], static_cast<uint32_t>(chunk.size()))) > 0) {
        if (r.body.size() + static_cast<size_t>(rc) > max_bytes) return done("answer too large", 0);
        r.body.append(chunk, 0, static_cast<size_t>(rc));
    }
    if (rc < 0) return done("sceHttpReadData", rc);
    r.ok = true;
    return done("", 0);
}

}  // namespace network
