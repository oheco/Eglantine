// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
#include <semaphore>
#include <string_view>
#include <dlfcn.h>
#include <native_buffer/native_buffer.h>
#include <native_image/native_image.h>
#include <native_window/external_window.h>
#include <poll.h>

namespace {

using Present = int (*)(void*, uint32_t, uint32_t);
using PresentObserved = int (*)(void*, uint32_t, uint32_t, void (*)(void*), void*);
using Headless = int (*)();

uint32_t ExpectedColor(int x, int y) {
    constexpr std::array colors{0xF35B79u, 0xFF946Eu, 0xFFD58Bu, 0x70D8BCu, 0x62B6F3u, 0xA58BF5u};
    if (x >= 15 && x < 305 && y >= 15 && y < 165) {
        const auto band = [x](int count) { return ((x - 14) * count - 1) / 290; };
        if (y < 137) {
            return colors[band(6)];
        }
        if (y >= 140) {
            return (255 * band(12) / 11) * 0x010101u;
        }
    }
    return 0x141316;
}

bool CheckPixels(OHNativeWindowBuffer* buffer, const BufferHandle& handle) {
    const bool bgra = handle.format == NATIVEBUFFER_PIXEL_FMT_BGRA_8888;
    if ((!bgra && handle.format != NATIVEBUFFER_PIXEL_FMT_RGBA_8888) || handle.width != 320 ||
        handle.height != 180 || handle.stride < handle.width * 4 ||
        int64_t{handle.stride} * handle.height > handle.size) {
        std::fprintf(stderr, "Unsupported buffer: stride=%d size=%d\n", handle.stride, handle.size);
        return false;
    }
    OH_NativeBuffer* native{};
    if (OH_NativeBuffer_FromNativeWindowBuffer(buffer, &native) != 0 || !native) {
        return false;
    }
    void* mapped{};
    const int result = OH_NativeBuffer_Map(native, &mapped);
    if (result != 0 || !mapped) {
        std::fprintf(stderr, "Cannot map consumer buffer: %d\n", result);
        return false;
    }
    unsigned mismatches{};
    for (int y = 0; y < handle.height; ++y) {
        const auto* row = static_cast<const uint8_t*>(mapped) + y * handle.stride;
        for (int x = 0; x < handle.width; ++x) {
            const auto* p = row + x * 4;
            const uint32_t rgb = (p[bgra ? 2 : 0] << 16) | (p[1] << 8) | p[bgra ? 0 : 2];
            const auto expected = ExpectedColor(x, y);
            if (rgb != expected || p[3] != 255) {
                if (!mismatches) {
                    std::fprintf(stderr, "Pixel (%d,%d) rgb=%06x alpha=%u expected=%06x\n", x, y,
                                 rgb, p[3], expected);
                }
                ++mismatches;
            }
        }
    }
    std::printf("consumer_pixels=%d stride=%d mismatches=%u\n", handle.width * handle.height,
                handle.stride, mismatches);
    return OH_NativeBuffer_Unmap(native) == 0 && mismatches == 0;
}

bool CheckFrame(OH_NativeImage* image, int width, int height, bool pixels) {
    OHNativeWindowBuffer* buffer{};
    int fence{-1};
    const int acquired = OH_NativeImage_AcquireNativeWindowBuffer(image, &buffer, &fence);
    if (acquired != 0 || !buffer) {
        std::fprintf(stderr, "No consumer buffer: %d\n", acquired);
        return false;
    }
    pollfd completion{fence, POLLIN, 0};
    const bool ready =
        fence < 0 || (poll(&completion, 1, 1000) > 0 && (completion.revents & POLLIN));
    bool valid = false;
    if (ready && OH_NativeWindow_NativeObjectReference(buffer) == 0) {
        const auto* handle = OH_NativeWindow_GetBufferHandleFromNative(buffer);
        if (handle) {
            std::printf("consumer_buffer=%dx%d format=%d\n", handle->width, handle->height,
                        handle->format);
            valid = handle->width == width && handle->height == height &&
                    (!pixels || CheckPixels(buffer, *handle));
        }
        OH_NativeWindow_NativeObjectUnreference(buffer);
    }
    const int released = OH_NativeImage_ReleaseNativeWindowBuffer(image, buffer, fence);
    return valid && released == 0;
}

bool CheckPresentation(Present present, PresentObserved observe, bool pixels) {
    constexpr int width = 320;
    constexpr int height = 180;
    std::binary_semaphore delivered(0);
    auto destroy = [](OH_NativeImage* image) { OH_NativeImage_Destroy(&image); };
    const std::unique_ptr<OH_NativeImage, decltype(destroy)> image(OH_ConsumerSurface_Create(),
                                                                   destroy);
    if (!image || OH_ConsumerSurface_SetDefaultSize(image.get(), width, height) != 0) {
        std::fprintf(stderr, "Cannot configure consumer surface\n");
        return false;
    }
    if (pixels && OH_ConsumerSurface_SetDefaultUsage(image.get(), NATIVEBUFFER_USAGE_CPU_READ |
                                                                    NATIVEBUFFER_USAGE_HW_RENDER) != 0) {
        std::fprintf(stderr, "Cannot request readable surface buffers\n");
        return false;
    }
    uint64_t id{};
    OHNativeWindow* native_window{};
    if (OH_NativeImage_GetSurfaceId(image.get(), &id) != 0 ||
        OH_NativeWindow_CreateNativeWindowFromSurfaceId(id, &native_window) != 0) {
        std::fprintf(stderr, "Cannot create a window from the consumer surface id\n");
        return false;
    }
    const std::unique_ptr<OHNativeWindow, decltype(&OH_NativeWindow_DestroyNativeWindow)> window(
        native_window, OH_NativeWindow_DestroyNativeWindow);
    if (!window || present(window.get(), 0, height) != -1) {
        std::fprintf(stderr, "Native window or size check failed\n");
        return false;
    }
    const OH_OnFrameAvailableListener listener{
        .context = &delivered,
        .onFrameAvailable =
            [](void* event) { static_cast<std::binary_semaphore*>(event)->release(); },
    };
    if (OH_NativeImage_SetOnFrameAvailableListener(image.get(), listener) != 0) {
        std::fprintf(stderr, "Cannot install the frame listener\n");
        return false;
    }
    const int result = present(window.get(), width, height);
    const bool received = result == 0 && delivered.try_acquire_for(std::chrono::seconds(1));
    OH_NativeImage_UnsetOnFrameAvailableListener(image.get());
    if (!received) {
        std::fprintf(stderr, "eglantine_present returned %d, no frame notification\n", result);
        return false;
    }
    std::printf("frame_notification=PASS\n");
    struct Probe {
        OH_NativeImage* image;
        bool pixels;
        bool valid;
    } probe{image.get(), pixels, false};
    const auto inspect = [](void* data) {
        auto& frame = *static_cast<Probe*>(data);
        frame.valid = CheckFrame(frame.image, width, height, frame.pixels);
    };
    return observe(window.get(), width, height, inspect, &probe) == 0 && probe.valid;
}

}

int main(int argc, char** argv) {
    const bool pixels = argc >= 2 && std::string_view(argv[argc - 1]) == "--pixels";
    const bool with_surface = pixels || (argc >= 2 && std::string_view(argv[argc - 1]) == "--surface");
    if (argc > (with_surface ? 3 : 2)) {
        std::fprintf(stderr, "Usage: %s [path/to/libeglantine_presenter.so] [--surface|--pixels]\n",
                     argv[0]);
        return 2;
    }
    const auto path =
        argc == (with_surface ? 3 : 2)
            ? std::filesystem::path(argv[1])
            : std::filesystem::path(argv[0]).parent_path() / "libeglantine_presenter.so";
    const std::unique_ptr<void, decltype(&dlclose)> library(
        dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL), dlclose);
    if (!library) {
        std::fprintf(stderr, "dlopen: %s\n", dlerror());
        return 1;
    }
    const auto headless = reinterpret_cast<Headless>(dlsym(library.get(), "eglantine_headless"));
    const auto present = reinterpret_cast<Present>(dlsym(library.get(), "eglantine_present"));
    if (!headless || !present || present(nullptr, 320, 180) != -1) {
        std::fprintf(stderr, "Presenter exports or null-window check failed\n");
        return 1;
    }
    if (const int result = headless(); result != 0) {
        std::fprintf(stderr, "eglantine_headless returned %d\n", result);
        return 1;
    }
    if (with_surface) {
        const auto observe =
            reinterpret_cast<PresentObserved>(dlsym(library.get(), "eglantine_present_observed"));
        if (!observe) {
            std::fprintf(stderr, "Missing eglantine_present_observed export\n");
            return 1;
        }
        if (!CheckPresentation(present, observe, pixels)) {
            return 1;
        }
    }
    std::printf("presenter=PASS null_window=PASS native_consumer=%s\n",
                with_surface ? "PASS" : "NOT_TESTED");
    return 0;
}
