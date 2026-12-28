// Servers that did not answer a moment ago. Asking them again each time costs every page
// seconds: an address that leads nowhere 3, one that keeps silent 30.
#pragma once

#include <cstdint>
#include <map>
#include <string>

#include "network/web.h"
#include "platform/threads.h"

namespace network {

// For several threads. Times in microseconds.
class Troubled {
public:
    static constexpr uint64_t kSilentUs = 10ull * 60 * 1000 * 1000, kOutOfOrderUs = 2ull * 60 * 1000 * 1000;

    // What became of a request that began at `began`.
    void answered(const std::string& url, const Reply& reply, uint64_t began, uint64_t now);
    // Whether its server is better left alone now; `reply` is then what it last said. Never
    // when no other server has answered since: then it is the network.
    bool known(const std::string& url, Reply& reply, uint64_t now) const;
    void forgive();  // the user wants all to be asked again

private:
    struct Trouble {
        int status = 0;
        std::string error;
        uint64_t began = 0, until = 0;
    };
    mutable platform::Mutex mutex_{"troubled"};
    std::map<std::string, Trouble> servers_;
    std::map<std::string, uint64_t> alive_;  // when each last gave a real answer
    uint64_t last_answer_ = 0;  // of any server
};

}  // namespace network
