// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstdint>

namespace Eglantine {

struct ClockHost {
    void* window;
    uint32_t width;
    uint32_t height;
    const char* files;
    const char* cache;
    const void* input;
    int (*read_button)(const void*, int);
    bool (*cancelled)(const void*);
};

using RunClock = int (*)(const ClockHost*);
using RunHomebrewFn = int (*)(const ClockHost*, int, int);

inline constexpr uint32_t Multicore = 1;
inline constexpr uint32_t ShaderCache = 2;
inline constexpr uint32_t AsyncShaders = 4;
inline constexpr uint32_t ResolutionMask = 3u << 3;
inline constexpr uint32_t ParallelGraphics = 32;
inline constexpr uint32_t DirectMemory = 64;
inline constexpr uint32_t NativeExecution = 128;
inline constexpr uint32_t CpuMask = DirectMemory | NativeExecution;
inline constexpr uint32_t FrameLimitShift = 8;
inline constexpr uint32_t FrameLimitMask = 3u << FrameLimitShift;
inline constexpr uint32_t TargetShift = 10;
inline constexpr uint32_t TargetMask = 7u << TargetShift;
inline constexpr uint32_t DefaultOptions = Multicore | ShaderCache | AsyncShaders | (1u << 3);

inline constexpr uint32_t RenderTarget(uint32_t options) {
    return (options & TargetMask) >> TargetShift;
}

inline constexpr bool ValidOptions(uint32_t value) {
    const auto target = RenderTarget(value);
    constexpr auto mask = Multicore | ShaderCache | AsyncShaders | ResolutionMask |
                          ParallelGraphics | CpuMask | FrameLimitMask | TargetMask;
    return (value & ~mask) == 0 && (value & CpuMask) != CpuMask &&
           (value & FrameLimitMask) != FrameLimitMask && (value & ResolutionMask) != ResolutionMask &&
           target <= 4 && (target == 0 || (value & ResolutionMask) == 0);
}

inline constexpr uint32_t FrameLimit(uint32_t options) {
    const auto index = (options & FrameLimitMask) >> FrameLimitShift;
    return index == 1 ? 30u : index == 2 ? 60u : 0u;
}

enum class Startup : uint32_t { Idle, Checking, Loading, Shaders, Waiting, Visible };
enum class Execution : uint32_t { Pending, Pages, Fastmem, Native };

struct GameSession {
    const char* id;
    const unsigned char* demo;
    std::size_t demo_size;
    std::uint32_t volume;
    bool docked;
    bool linear;
    bool (*paused)(const void*);
    void (*set_state)(const void*, int);
    void (*frame)(const void*);
    std::uint64_t (*extent)(const void*);
    std::uint32_t options;
    void (*progress)(const void*, Startup, std::uint32_t, std::uint32_t);
    void (*execution)(const void*, Execution);
};

using RunGameFn = int (*)(const ClockHost*, const GameSession*);
using LibraryReply = void (*)(void*, const char*, std::size_t);
using LibraryFn = int (*)(const char*, const char*, const char*, const char* const*, const int*,
                          std::size_t, LibraryReply, void*);

}
