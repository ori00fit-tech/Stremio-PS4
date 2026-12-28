#include "network/troubled.h"

namespace network {

void Troubled::answered(const std::string& url, const Reply& reply, uint64_t began, uint64_t now) {
    const bool silent = reply.status == 0, broken = reply.status >= 502 && reply.status <= 504;
    const std::string server = server_of(url);
    const platform::Lock lock(mutex_);
    if (!silent) last_answer_ = now;
    if (!silent && !broken) {
        if (alive_.size() > 200) alive_.clear();
        alive_[server] = now;
    } else if (const auto at = alive_.find(server); at != alive_.end() && at->second > began) {
        return;  // it answered something else meanwhile: only this request had no luck
    }
    if ((silent || broken) && !is_private(url)) servers_[server] = {reply.status, reply.error, began, now + (silent ? kSilentUs : kOutOfOrderUs)};
    else servers_.erase(server);
}

bool Troubled::known(const std::string& url, Reply& reply, uint64_t now) const {
    const platform::Lock lock(mutex_);
    const auto at = servers_.find(server_of(url));
    if (at == servers_.end() || now >= at->second.until || last_answer_ <= at->second.began) return false;
    reply.status = at->second.status;
    reply.error = at->second.error;
    reply.body.clear();
    return true;
}

void Troubled::forgive() {
    const platform::Lock lock(mutex_);
    servers_.clear();
}

}  // namespace network
