// Measures what an engine with many peers needs from the console, without any peer:
// both ends of every connection are here.
#pragma once

#include <cstdint>
#include <string>

namespace server {

struct Capacity {
    int asked = 0, connections = 0;  // open at the same time, each has two sockets
    int answered = 0;                // of these, how many carried a block unharmed
    bool no_waiting = false;         // a socket can be asked without waiting
    bool datagrams = false;          // UDP
    uint32_t milliseconds = 0;
    std::string stopped_by;          // "" when all were opened
};
Capacity measure_capacity(int connections);

// The address of this device in its network, 0 when there is none. Sends nothing.
uint32_t network_address();
// Whether somebody accepts connections there.
bool is_open(uint32_t address, uint16_t port);

}  // namespace server
