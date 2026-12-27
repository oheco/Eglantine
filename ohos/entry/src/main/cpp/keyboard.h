// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <bitset>
#include <functional>
#include <memory>
#include <multimodalinput/oh_key_code.h>

namespace Eglantine {

constexpr int SdlScancode(int code) {
    if (code >= KEYCODE_A && code <= KEYCODE_Z) {
        return 4 + (code - KEYCODE_A);
    }
    if (code >= KEYCODE_1 && code <= KEYCODE_9) {
        return 30 + (code - KEYCODE_1);
    }
    switch (code) {
    case KEYCODE_0:
        return 39;
    case KEYCODE_ENTER:
        return 40;
    case KEYCODE_SPACE:
        return 44;
    case KEYCODE_MINUS:
        return 45;
    case KEYCODE_EQUALS:
        return 46;
    case KEYCODE_DPAD_RIGHT:
        return 79;
    case KEYCODE_DPAD_LEFT:
        return 80;
    case KEYCODE_DPAD_DOWN:
        return 81;
    case KEYCODE_DPAD_UP:
        return 82;
    default:
        return 0;
    }
}

template <typename Callback>
constexpr void ForEachScancode(Callback visit) {
    for (int code = KEYCODE_0; code <= KEYCODE_EQUALS; ++code) {
        if (const int scan = SdlScancode(code)) {
            visit(scan);
        }
    }
}

class WindowKeyboard {
public:
    WindowKeyboard() = default;
    WindowKeyboard(const WindowKeyboard&) = delete;
    WindowKeyboard& operator=(const WindowKeyboard&) = delete;

    ~WindowKeyboard() {
        ReleaseHeldKeys();
    }

    template <typename Keyboard>
    void Attach(const std::shared_ptr<Keyboard>& keyboard) {
        Detach();
        send = [target = std::weak_ptr<Keyboard>{keyboard}](int code, bool down) {
            if (const auto device = target.lock()) {
                if (down) {
                    device->PressKey(code);
                } else {
                    device->ReleaseKey(code);
                }
            }
        };
    }

    void Detach() {
        ReleaseHeldKeys();
        send = {};
    }

    void SetFocused(bool active) {
        focused = active;
        if (!focused) {
            ReleaseHeldKeys();
        }
    }

    int KeyEvent(int code, bool down) {
        const int scan = SdlScancode(code);
        if (!focused || !scan) {
            return 0;
        }
        if (held[scan] != down) {
            held[scan] = down;
            if (send) {
                send(scan, down);
            }
        }
        return scan;
    }

    int PressedCount() const {
        return static_cast<int>(held.count());
    }

private:
    void ReleaseHeldKeys() {
        const auto previous = held;
        held.reset();
        if (send) {
            for (std::size_t scan = 0; scan < previous.size(); ++scan) {
                if (previous[scan]) {
                    send(static_cast<int>(scan), false);
                }
            }
        }
    }

    std::bitset<128> held;
    bool focused{};
    std::function<void(int, bool)> send;
};

}
