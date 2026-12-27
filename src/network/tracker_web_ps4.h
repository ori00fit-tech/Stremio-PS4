// Lets the torrent engine ask trackers on the web.
#pragma once

#include <memory>
#include <string>

#include "network/http_ps4.h"
#include "torrent/trackers.h"

namespace network {

class TrackerWeb : public torrent::Fetcher {
public:
    explicit TrackerWeb(HttpClient& http) : http_(http) {}
    bool fetch(const std::string& url, std::string& body) override {
        if (canceller_.cancelled()) return false;
        HttpResult r = http_.get(url, 256 * 1024, &canceller_);
        body = std::move(r.body);
        return r.ok && r.status == 200;
    }
    void cancel() override { canceller_.cancel(); }

private:
    HttpClient& http_;
    Canceller canceller_;
};

}  // namespace network
