// SPDX-License-Identifier: GPL-3.0-or-later

#include <cassert>
#include <cstdio>
#include <memory>
#include "common/settings_input.h"
#include "input_common/drivers/keyboard.h"
#include "keyboard.h"

int main() {
    constexpr PadIdentifier pad{};
    constexpr int a = Settings::NativeKeyboard::A;
    constexpr int up = Settings::NativeKeyboard::Up;
    static_assert(Eglantine::SdlScancode(KEYCODE_A) == a);
    static_assert(Eglantine::SdlScancode(KEYCODE_DPAD_UP) == up);
    static_assert(Eglantine::SdlScancode(KEYCODE_MINUS) == Settings::NativeKeyboard::Minus);
    static_assert(Eglantine::SdlScancode(KEYCODE_EQUALS) == Settings::NativeKeyboard::Plus);
    auto device = std::make_shared<InputCommon::Keyboard>("keyboard");
    device->PreSetButton(pad, a);
    device->PreSetButton(pad, up);
    int transitions{};
    const int token = device->SetCallback({pad, EngineInputType::Button, a, {[&] { ++transitions; }}});
    {
        Eglantine::WindowKeyboard keyboard;
        keyboard.Attach(device);
        keyboard.KeyEvent(KEYCODE_A, true);
        assert(!device->GetButton(pad, a));
        keyboard.SetFocused(true);
        keyboard.KeyEvent(KEYCODE_A, true);
        keyboard.KeyEvent(KEYCODE_A, true);
        keyboard.KeyEvent(KEYCODE_DPAD_UP, true);
        assert(device->GetButton(pad, a) && device->GetButton(pad, up));
        assert(transitions == 1);
        keyboard.SetFocused(false);
        keyboard.SetFocused(false);
        assert(!device->GetButton(pad, a) && !device->GetButton(pad, up));
        assert(transitions == 2);
        keyboard.SetFocused(true);
        keyboard.KeyEvent(KEYCODE_A, true);
        keyboard.KeyEvent(KEYCODE_A, false);
        keyboard.KeyEvent(KEYCODE_A, false);
        assert(!device->GetButton(pad, a) && transitions == 4);
        keyboard.KeyEvent(KEYCODE_A, true);
        keyboard.Detach();
        assert(!device->GetButton(pad, a) && transitions == 6);
        keyboard.KeyEvent(KEYCODE_A, true);
        assert(!device->GetButton(pad, a));
        keyboard.Attach(device);
        assert(keyboard.PressedCount() == 0);
        keyboard.KeyEvent(KEYCODE_A, true);
    }
    assert(!device->GetButton(pad, a) && transitions == 8);
    device->DeleteCallback(token);
    std::puts("InputCommon::Keyboard port 0: focus, chords, callbacks, detach and teardown passed");
}
