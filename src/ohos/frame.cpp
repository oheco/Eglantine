// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdint>
#include <cstdio>
#include <native_buffer/native_buffer.h>
#include <native_window/external_window.h>
#include <poll.h>
#include <vector>
#include "common/diag_image.h"
#include "common/scope_exit.h"
#include "ohos/frame.h"

namespace Eglantine {
namespace {

bool ReadFrame(OHNativeWindowBuffer* buffer, int fence, bool check_clock, bool capture) {
    pollfd completion{fence, POLLIN, 0};
    if (fence >= 0 && (poll(&completion, 1, 2000) <= 0 || !(completion.revents & POLLIN))) {
        return false;
    }
    if (OH_NativeWindow_NativeObjectReference(buffer) != 0) {
        return false;
    }
    SCOPE_EXIT { OH_NativeWindow_NativeObjectUnreference(buffer); };
    const auto* handle = OH_NativeWindow_GetBufferHandleFromNative(buffer);
    if (!handle || handle->width != 320 || handle->height != 180 ||
        handle->stride < handle->width * 4 || int64_t{handle->stride} * handle->height > handle->size) {
        return false;
    }
    const bool bgra = handle->format == NATIVEBUFFER_PIXEL_FMT_BGRA_8888;
    if (!bgra && handle->format != NATIVEBUFFER_PIXEL_FMT_RGBA_8888) {
        std::fprintf(stderr, "clock_frame=FAIL format=%d\n", handle->format);
        return false;
    }
    std::vector<uint8_t> rgba;
    if (capture) {
        rgba.resize(static_cast<size_t>(handle->width) * handle->height * 4);
    }
    OH_NativeBuffer* native{};
    void* mapped{};
    if (OH_NativeBuffer_FromNativeWindowBuffer(buffer, &native) != 0 || !native ||
        OH_NativeBuffer_Map(native, &mapped) != 0 || !mapped) {
        return false;
    }
    unsigned errors{};
    for (int y = 0; y < handle->height; ++y) {
        const auto* row = static_cast<const uint8_t*>(mapped) + y * handle->stride;
        for (int x = 0; x < handle->width; ++x) {
            const auto* p = row + x * 4;
            if (capture) {
                auto* out = rgba.data() + (y * handle->width + x) * 4;
                out[0] = p[bgra ? 2 : 0];
                out[1] = p[1];
                out[2] = p[bgra ? 0 : 2];
                out[3] = p[3];
            }
            if (!check_clock) {
                continue;
            }
            const bool red = x < handle->width / 2;
            if (p[bgra ? 2 : 0] != (red ? 255 : 0) || p[1] != (red ? 0 : 255) ||
                p[bgra ? 0 : 2] != 0 || p[3] != 255) {
                if (!errors) {
                    std::fprintf(stderr, "clock_pixel x=%d y=%d bytes=%u,%u,%u,%u format=%d\n",
                                 x, y, p[0], p[1], p[2], p[3], handle->format);
                }
                ++errors;
            }
        }
    }
    if (check_clock) {
        std::printf("clock_pixels=%d mismatches=%u\n", handle->width * handle->height, errors);
    }
    if (OH_NativeBuffer_Unmap(native) != 0 || errors != 0) {
        return false;
    }
    return !capture || Common::DiagRequest::WritePng("frame.png", handle->width, handle->height, rgba);
}

}

bool ConsumeFrame(OH_NativeImage* image, bool check_clock, bool capture) {
    OHNativeWindowBuffer* buffer{};
    int fence{-1};
    const auto status = OH_NativeImage_AcquireNativeWindowBuffer(image, &buffer, &fence);
    if (status != 0 || !buffer) {
        std::fprintf(stderr, "clock_frame=FAIL acquire=%d\n", status);
        return false;
    }
    const bool correct = (!check_clock && !capture) || ReadFrame(buffer, fence, check_clock, capture);
    return OH_NativeImage_ReleaseNativeWindowBuffer(image, buffer, fence) == 0 && correct;
}

}
