// Web over libSceHttp.
#pragma once

#include <vector>

#include "network/http_ps4.h"
#include "network/web.h"

namespace network {

class ConsoleWeb : public Web {
public:
    explicit ConsoleWeb(HttpClient& client) : client_(client) {}
    ~ConsoleWeb() override;

    Reply request(const std::string& method, const std::string& url, const std::string& body,
                  size_t max_bytes) override;
    // Sent to this server only, wherever a redirect may lead. Never written to the log.
    void set_header(const std::string& server, const std::string& name, const std::string& value) { header_ = {server, name, value}; }
    // From any thread, for good: ends a running request and refuses later ones.
    void cancel() { canceller_.cancel(); }

private:
    // Two, because the pictures come from one server that redirects to another.
    static constexpr size_t kConnections = 2;
    struct Connection {
        std::string server;
        int id = -1;
    };

    HttpResult once(const std::string& method, const std::string& url, const std::string& body, size_t max_bytes);
    HttpResult send(int connection, const std::string& method, const std::string& url, const std::string& body,
                    size_t max_bytes);

    struct Header {
        std::string server, name, value;
    };
    HttpClient& client_;
    Header header_;
    Canceller canceller_;
    int template_ = -1;
    std::vector<Connection> connections_;  // the last one was used last
};

}  // namespace network
