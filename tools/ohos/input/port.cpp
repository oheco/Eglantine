// SPDX-License-Identifier: GPL-3.0-or-later

#include "input_common/drivers/keyboard.h"
#include "keyboard.h"
#include "keyboard_port.h"

extern "C" __attribute__((visibility("default"))) Eglantine::KeyboardPort eglantine_keyboard_v1() {
    using InputCommon::Keyboard;
    auto* keyboard = new Keyboard("keyboard");
    Eglantine::ForEachScancode([keyboard](int scan) { keyboard->PreSetButton({}, scan); });
    return {
        keyboard,
        [](void* data, int code, bool down) {
            auto& target = *static_cast<Keyboard*>(data);
            if (down) {
                target.PressKey(code);
            } else {
                target.ReleaseKey(code);
            }
        },
        [](const void* data, int code) {
            return static_cast<const Keyboard*>(data)->GetButton({}, code);
        },
        [](void* data) { delete static_cast<Keyboard*>(data); },
    };
}
