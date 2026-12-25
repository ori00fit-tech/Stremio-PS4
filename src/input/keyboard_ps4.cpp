#include "input/keyboard_ps4.h"

#include <orbis/ImeDialog.h>
#include <orbis/Sysmodule.h>
#include <orbis/UserService.h>
#include <orbis/libkernel.h>

#include <algorithm>
#include <cstdio>
#include <iterator>

#include "ui/utf8.h"

// The use of the dialog follows OrbisMozi (https://github.com/goph-R/OrbisMozi).
namespace input {
namespace {

constexpr size_t kMaxCharacters = 255;
constexpr uint32_t kSecret = 4;

// The console's wide characters have 16 bits, this compiler's 32.
void to_utf16(const std::string& in, char16_t* out, size_t room) {
    size_t n = 0;
    for (size_t i = 0; i < in.size() && n + 2 < room;) {
        const uint32_t c = ui::next_codepoint(in, i);
        if (c < 0x10000) {
            out[n++] = static_cast<char16_t>(c);
        } else {
            out[n++] = static_cast<char16_t>(0xD800 + ((c - 0x10000) >> 10));
            out[n++] = static_cast<char16_t>(0xDC00 + ((c - 0x10000) & 0x3FF));
        }
    }
    out[n] = 0;
}

std::string to_utf8(const char16_t* in) {
    std::string out;
    for (; *in; ++in) {
        uint32_t c = *in;
        if (c >= 0xD800 && c < 0xDC00 && in[1] >= 0xDC00 && in[1] < 0xE000)
            c = 0x10000 + ((c - 0xD800) << 10) + (*++in - 0xDC00);
        ui::append_utf8(out, c);
    }
    return out;
}

std::string failed(const char* step, int code) {
    char text[80];
    std::snprintf(text, sizeof text, "%s failed 0x%08X", step, static_cast<unsigned>(code));
    return text;
}

}  // namespace

KeyboardResult edit_text(const std::string& title, bool secret, std::string& text, std::string& error,
                         const std::function<void()>& redraw) {
    int rc = sceSysmoduleLoadModule(ORBIS_SYSMODULE_IME_DIALOG);
    if (rc < 0) return error = failed("load the keyboard", rc), KeyboardResult::Failed;
    int user = -1;
    rc = sceUserServiceGetInitialUser(&user);
    if (rc < 0) return error = failed("user", rc), KeyboardResult::Failed;

    // They are the dialog's until it ends.
    static char16_t buffer[kMaxCharacters + 1], title_text[64];
    to_utf16(text, buffer, std::size(buffer));
    to_utf16(title, title_text, std::size(title_text));
    OrbisImeDialogSetting setting = {};
    setting.userId = static_cast<uint32_t>(user);
    setting.type = ORBIS_TYPE_BASIC_LATIN;
    setting.option = secret ? kSecret : 0;
    setting.maxTextLength = kMaxCharacters;
    setting.inputTextBuffer = reinterpret_cast<wchar_t*>(buffer);
    setting.posx = 960;
    setting.posy = 540;
    setting.horizontalAlignment = ORBIS_H_CENTER;
    setting.verticalAlignment = ORBIS_V_CENTER;
    setting.title = reinterpret_cast<const wchar_t*>(title_text);
    rc = sceImeDialogInit(&setting, nullptr);
    if (rc < 0) return error = failed("sceImeDialogInit", rc), KeyboardResult::Failed;

    OrbisDialogStatus status;
    while ((status = sceImeDialogGetStatus()) == ORBIS_DIALOG_STATUS_RUNNING) redraw();
    OrbisDialogResult result = {};
    rc = sceImeDialogGetResult(&result);
    sceImeDialogTerm();
    KeyboardResult outcome = KeyboardResult::Cancelled;
    if (status != ORBIS_DIALOG_STATUS_STOPPED || rc < 0) {
        error = failed("keyboard", rc);
        outcome = KeyboardResult::Failed;
    } else if (result.endstatus == ORBIS_DIALOG_OK) {
        text = to_utf8(buffer);
        outcome = KeyboardResult::Done;
    }
    std::fill(std::begin(buffer), std::end(buffer), u'\0');  // it may have been a password
    return outcome;
}

}  // namespace input
