// SPDX-License-Identifier: GPL-3.0-or-later

#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fcntl.h>
#include <memory>
#include <native_buffer/native_buffer.h>
#include <native_image/native_image.h>
#include <native_window/external_window.h>
#include <semaphore>
#include <string_view>
#include <thread>
#include "common/scope_exit.h"
#include "ohos/clock_runner.h"
#include "ohos/frame.h"
#include "ohos/homebrew.h"
#include "ohos/nup_game.h"

namespace {

bool IsIsolated(const std::filesystem::path& work) {
    const auto matches = [](const char* name, const std::filesystem::path& expected) {
        const auto* path = std::getenv(name);
        return path && path == expected;
    };
    return matches("HOME", work) && matches("TMPDIR", work) &&
           matches("XDG_DATA_HOME", work / "data") && matches("XDG_CACHE_HOME", work / "cache") &&
           matches("XDG_CONFIG_HOME", work / "config") && std::filesystem::is_empty(work);
}

}

int main(int argc, char** argv) {
    bool vulkan{};
    bool nx2{};
    bool capture{};
    bool missing_surface{};
    bool exefs{};
    bool nup{};
    bool inspect{};
    std::uint32_t cpu{};
    std::filesystem::path source;
    unsigned seconds{};
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        if (arg == "--vulkan") {
            vulkan = true;
        } else if (arg == "--capture") {
            capture = true;
        } else if (arg == "--nx2") {
            nx2 = true;
        } else if (arg == "--missing-surface") {
            missing_surface = true;
        } else if (arg == "--cpu" && i + 1 < argc) {
            const std::string_view mode{argv[++i]};
            if (mode == "pages") {
                cpu = 0;
            } else if (mode == "fastmem") {
                cpu = Eglantine::DirectMemory;
            } else if (mode == "nce") {
                cpu = Eglantine::NativeExecution;
            } else {
                return 1;
            }
        } else if ((arg == "--nro" || arg == "--exefs" || arg == "--nup" || arg == "--inspect-nup") &&
                   source.empty() && i + 1 < argc) {
            exefs = arg == "--exefs";
            inspect = arg == "--inspect-nup";
            nup = arg == "--nup" || inspect;
            source = argv[++i];
            if (!source.is_absolute()) {
                return 1;
            }
        } else if (arg == "--max-seconds" && !seconds && i + 1 < argc) {
            const std::string_view value{argv[++i]};
            const auto end = value.data() + value.size();
            const auto parsed = std::from_chars(value.data(), end, seconds);
            if (parsed.ec != std::errc{} || parsed.ptr != end || !seconds || seconds > 300) {
                return 1;
            }
        } else {
            return 1;
        }
    }
    if (capture && (!vulkan || missing_surface)) {
        return 1;
    }
    const auto work = std::filesystem::current_path();
    if (!IsIsolated(work)) {
        std::fprintf(stderr, "Run through tools/ohos/core/verify.py in an isolated profile\n");
        return 1;
    }
    std::optional<Eglantine::Homebrew> program;
    if (!source.empty()) {
        if (nx2 || missing_surface) {
            return 1;
        }
        if (nup) {
            const int parent = Eglantine::HomebrewInput::OpenDirectory(source.parent_path());
            if (parent < 0) {
                return 2;
            }
            SCOPE_EXIT { close(parent); };
            const int fd = openat(parent, source.filename().c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
            if (fd < 0) {
                return 2;
            }
            SCOPE_EXIT { close(fd); };
            const auto info = Eglantine::InspectNup(fd, true);
            if (!info) {
                std::fprintf(stderr, "nup_toc=FAIL invalid archive or missing launch program\n");
                return 2;
            }
            if (inspect) {
                return 0;
            }
            program = Eglantine::Homebrew{source, info->nx2};
        } else {
            program = Eglantine::PrepareHomebrew(work, source, exefs);
        }
        if (!program) {
            return 2;
        }
        if (!seconds) {
            seconds = 30;
        }
    } else if (seconds) {
        return 1;
    }
    Eglantine::ClockHost host{};
    host.width = 320;
    host.height = 180;
    if (missing_surface) {
        return vulkan ? Eglantine::BootClock(work, nx2, &host) : 1;
    }
    if (!vulkan) {
        return program ? Eglantine::RunHomebrew(*program, seconds, nullptr, cpu)
                       : Eglantine::BootClock(work, nx2, nullptr, {}, cpu);
    }
    std::counting_semaphore<> available{0};
    const auto destroy = [](OH_NativeImage* image) { OH_NativeImage_Destroy(&image); };
    const std::unique_ptr<OH_NativeImage, decltype(destroy)> image{OH_ConsumerSurface_Create(), destroy};
    uint64_t id{};
    OHNativeWindow* native_window{};
    if (!image || OH_ConsumerSurface_SetDefaultSize(image.get(), host.width, host.height) != 0 ||
        OH_ConsumerSurface_SetDefaultUsage(image.get(), NATIVEBUFFER_USAGE_CPU_READ |
                                                           NATIVEBUFFER_USAGE_HW_RENDER) != 0 ||
        OH_NativeImage_GetSurfaceId(image.get(), &id) != 0 ||
        OH_NativeWindow_CreateNativeWindowFromSurfaceId(id, &native_window) != 0 || !native_window) {
        std::fprintf(stderr, "clock_surface=FAIL\n");
        return 11;
    }
    const std::unique_ptr<OHNativeWindow, decltype(&OH_NativeWindow_DestroyNativeWindow)> window{
        native_window, OH_NativeWindow_DestroyNativeWindow};
    host.window = window.get();
    const OH_OnFrameAvailableListener listener{
        .context = &available,
        .onFrameAvailable = [](void* event) { static_cast<std::counting_semaphore<>*>(event)->release(); },
    };
    if (OH_NativeImage_SetOnFrameAvailableListener(image.get(), listener) != 0) {
        return 11;
    }
    SCOPE_EXIT { OH_NativeImage_UnsetOnFrameAvailableListener(image.get()); };
    if (program) {
        bool captured{};
        std::jthread consumer{[&](std::stop_token stop) {
            for (;;) {
                if (!available.try_acquire_for(std::chrono::milliseconds{25})) {
                    if (stop.stop_requested()) {
                        break;
                    }
                    continue;
                }
                if (Eglantine::ConsumeFrame(image.get(), false, capture && !captured) && capture) {
                    captured = true;
                }
            }
        }};
        const int result = Eglantine::RunHomebrew(*program, seconds, &host, cpu);
        consumer.request_stop();
        consumer.join();
        if (capture && !captured && (result == 0 || result == 124)) {
            std::fprintf(stderr, "capture=NO_FRAME\n");
            return result == 0 ? 15 : result;
        }
        return result;
    }
    return Eglantine::BootClock(work, nx2, &host, [&] {
        if (!available.try_acquire_for(std::chrono::seconds{3})) {
            std::fprintf(stderr, "clock_frame=FAIL notification timeout\n");
            return false;
        }
        return Eglantine::ConsumeFrame(image.get(), true, capture);
    }, cpu);
}
