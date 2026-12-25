// DualShock 4 input.
#pragma once

#include <cstdint>

namespace input {

class Pad {
public:
    int init();  // 0 or the error code
    void poll();
    bool connected() const { return connected_; }
    uint32_t held() const { return held_; }        // ORBIS_PAD_BUTTON_* bits
    uint32_t pressed() const { return pressed_; }  // went down since the last poll

private:
    int handle_ = -1;
    bool connected_ = false;
    uint32_t held_ = 0, pressed_ = 0;
};

}  // namespace input
