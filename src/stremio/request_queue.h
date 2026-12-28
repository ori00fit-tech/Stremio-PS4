// The requests of the library that wait for a worker. What a screen shows goes first, then
// the lists of the home screen, and last what is only asked for ahead. Not for several
// threads at once.
#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace stremio {

struct WebRequest {
    enum class Kind { Now, List, Ahead };
    uint64_t id = 0;  // 0: nobody waits for it
    std::string method, url, body;
    Kind kind = Kind::Now;
    std::vector<uint64_t> others;  // get the same answer
};

class RequestQueue {
public:
    explicit RequestQueue(int workers) : workers_(workers) {}

    void push(WebRequest r) {
        // Asked for ahead and wanted now: once is enough.
        if (r.kind != WebRequest::Kind::Ahead && r.method == "GET") {
            const auto same = std::find_if(waiting_.begin(), waiting_.end(), [&](const WebRequest& w) { return w.kind == WebRequest::Kind::Ahead && w.url == r.url; });
            if (same != waiting_.end()) {
                r.others.push_back(same->id);
                r.others.insert(r.others.end(), same->others.begin(), same->others.end());
                waiting_.erase(same);
            }
        }
        waiting_.push_back(std::move(r));
    }

    // Whoever gets one calls done() afterwards. Lists never take all workers and what is
    // asked for ahead only half of them: the page that is opened meanwhile would have to wait.
    bool next(WebRequest& out) {
        using Kind = WebRequest::Kind;
        for (const Kind kind : {Kind::Now, Kind::List, Kind::Ahead}) {
            if (kind == Kind::List && lists_ + ahead_ >= workers_ - 1) return false;
            if (kind == Kind::Ahead && ahead_ >= workers_ / 2) return false;
            const auto at = std::find_if(waiting_.begin(), waiting_.end(), [kind](const WebRequest& r) { return r.kind == kind; });
            if (at == waiting_.end()) continue;
            out = std::move(*at);
            waiting_.erase(at);
            lists_ += kind == Kind::List;
            ahead_ += kind == Kind::Ahead;
            return true;
        }
        return false;
    }

    void done(const WebRequest& r) {
        lists_ -= r.kind == WebRequest::Kind::List;
        ahead_ -= r.kind == WebRequest::Kind::Ahead;
    }

    size_t size() const { return waiting_.size(); }

private:
    const int workers_;
    std::deque<WebRequest> waiting_;
    int lists_ = 0, ahead_ = 0;  // being fetched
};

}  // namespace stremio
