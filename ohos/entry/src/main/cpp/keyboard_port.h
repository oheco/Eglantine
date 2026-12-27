// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

namespace Eglantine {

struct KeyboardPort {
    void* device;
    void (*set)(void*, int, bool);
    bool (*get)(const void*, int);
    void (*destroy)(void*);
};

using CreateKeyboardPort = KeyboardPort (*)();

}
