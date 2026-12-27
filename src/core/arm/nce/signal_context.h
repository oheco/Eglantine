// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstring>
#include <signal.h>

namespace Core::NCE {

inline fpsimd_context* FindFloatingPointState(mcontext_t& context) {
    auto* data = reinterpret_cast<std::byte*>(context.__reserved);
    std::size_t remaining = sizeof(context.__reserved);
    while (remaining >= sizeof(_aarch64_ctx)) {
        _aarch64_ctx header;
        std::memcpy(&header, data, sizeof(header));
        if (header.magic == 0 || header.size < sizeof(header) || header.size > remaining ||
            header.size % 16 != 0) {
            return nullptr;
        }
        if (header.magic == FPSIMD_MAGIC) {
            return header.size == sizeof(fpsimd_context) ? reinterpret_cast<fpsimd_context*>(data)
                                                         : nullptr;
        }
        data += header.size;
        remaining -= header.size;
    }
    return nullptr;
}

}
