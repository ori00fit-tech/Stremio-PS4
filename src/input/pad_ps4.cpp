#include "input/pad_ps4.h"

#include <orbis/Pad.h>
#include <orbis/UserService.h>

namespace input {

int Pad::init() {
    sceUserServiceInitialize(nullptr);
    int user = -1;
    int rc = sceUserServiceGetInitialUser(&user);
    if (rc < 0) return rc;
    rc = scePadInit();
    if (rc < 0) return rc;
    handle_ = scePadOpen(user, ORBIS_PAD_PORT_TYPE_STANDARD, 0, nullptr);
    return handle_ < 0 ? handle_ : 0;
}

void Pad::poll() {
    pressed_ = 0;
    if (handle_ < 0) return;
    OrbisPadData data = {};
    uint32_t now = 0;
    connected_ = scePadReadState(handle_, &data) >= 0 && data.connected;
    if (connected_) {
        now = data.buttons;
        // The left stick doubles as the D-pad.
        if (data.leftStick.y < 64) now |= ORBIS_PAD_BUTTON_UP;
        if (data.leftStick.y > 192) now |= ORBIS_PAD_BUTTON_DOWN;
        if (data.leftStick.x < 64) now |= ORBIS_PAD_BUTTON_LEFT;
        if (data.leftStick.x > 192) now |= ORBIS_PAD_BUTTON_RIGHT;
    }
    pressed_ = now & ~held_;
    held_ = now;
}

}  // namespace input
