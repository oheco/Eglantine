// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdio>
#include <vector>
#include "dynarmic/tests/A64/testenv.h"
#include "gradient.h"

extern "C" const std::uint32_t eglantine_gray_steps[7];

namespace Eglantine {

bool ComputeGuestGradient(Gradient& output) {
    constexpr u64 Data = 0x4000;
    constexpr u32 Maximum = 255;
    A64TestEnv env;
    env.code_mem.assign(std::begin(eglantine_gray_steps), std::end(eglantine_gray_steps));
    env.ticks_left = 128;
    Dynarmic::A64::UserConfig config{};
    config.callbacks = &env;
    config.code_cache_size = 8 * 1024 * 1024;
    Dynarmic::A64::Jit cpu{config};
    cpu.SetRegister(0, 0);
    cpu.SetRegister(1, Data);
    cpu.SetRegister(3, Maximum);
    cpu.SetRegister(4, output.size() - 1);
    cpu.Run();
    if (cpu.GetPC() != sizeof(eglantine_gray_steps) - sizeof(u32) ||
        cpu.GetRegister(0) != output.size() || env.modified_memory.size() != sizeof(output)) {
        return false;
    }
    for (size_t i = 0; i < output.size(); ++i) {
        const auto gray = env.MemoryRead(Data + sizeof(u32) * i, sizeof(u32));
        if (gray != Maximum * i / (output.size() - 1)) {
            return false;
        }
        output[i] = static_cast<u32>(gray) * 0x010101u;
    }
    std::printf("dynarmic_guest=PASS gray_steps=%zu\n", output.size());
    return true;
}

}
