#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <napi/native_api.h>
#include <native_buffer/native_buffer.h>
#include <native_image/graphic_error_code.h>
#include <native_image/native_image.h>
#include <native_window/external_window.h>
#include <poll.h>

namespace {

#if defined(EGLANTINE_HD_SAMPLE)
constexpr int Width = 960;
constexpr int Height = 540;
#else
constexpr int Width = 320;
constexpr int Height = 180;
#endif

void Release(void* data) {
    auto* image = static_cast<OH_NativeImage*>(data);
    OH_NativeImage_Destroy(&image);
}

template <bool ReadPixels>
napi_value Sample(napi_env env, napi_callback_info info) {
    void* data{};
    napi_value value{};
    napi_get_undefined(env, &value);
    if (napi_get_cb_info(env, info, nullptr, nullptr, nullptr, &data) != napi_ok || !data) {
        napi_throw_error(env, nullptr, "No consumer");
        return nullptr;
    }
    auto* image = static_cast<OH_NativeImage*>(data);
    OHNativeWindowBuffer* buffer{};
    int fence{-1};
    if (OH_NativeImage_AcquireNativeWindowBuffer(image, &buffer, &fence) || !buffer) {
        return value;
    }
    if constexpr (!ReadPixels) {
        const int status = OH_NativeImage_ReleaseNativeWindowBuffer(image, buffer, fence);
        if (status == NATIVE_ERROR_BUFFER_NOT_IN_CACHE) {
            napi_get_null(env, &value);
        } else {
            napi_create_int32(env, status, &value);
        }
        return value;
    }
    pollfd completion{fence, POLLIN, 0};
    const auto ready = fence < 0 ? 1 : poll(&completion, 1, 1500);
    if (ready == 0 || (ready < 0 && errno == EINTR)) {
        const int status = OH_NativeImage_ReleaseNativeWindowBuffer(image, buffer, fence);
        if (status && status != NATIVE_ERROR_BUFFER_NOT_IN_CACHE) {
            napi_throw_error(env, nullptr, "Unable to return a pending game frame");
            return nullptr;
        }
        napi_get_boolean(env, false, &value);
        return value;
    }
    bool ok = fence < 0 || (ready > 0 && (completion.revents & POLLIN));
    const int reference = ok ? OH_NativeWindow_NativeObjectReference(buffer) : -1;
    if (reference == 0) {
        const auto* handle = OH_NativeWindow_GetBufferHandleFromNative(buffer);
        OH_NativeBuffer* native{};
        void* mapped{};
        ok = handle && handle->width == Width && handle->height == Height && handle->stride >= Width * 4 &&
             int64_t{handle->stride} * Height <= handle->size &&
              (handle->format == NATIVEBUFFER_PIXEL_FMT_RGBA_8888 ||
               handle->format == NATIVEBUFFER_PIXEL_FMT_BGRA_8888);
        const int from = ok ? OH_NativeBuffer_FromNativeWindowBuffer(buffer, &native) : -1;
        const int map = from == 0 && native ? OH_NativeBuffer_Map(native, &mapped) : -1;
        ok = map == 0 && mapped;
        if (!ok) {
            std::fprintf(stderr, "frame_map=%d from=%d width=%d height=%d stride=%d size=%d format=%d\n",
                         map, from, handle ? handle->width : -1, handle ? handle->height : -1,
                         handle ? handle->stride : -1, handle ? handle->size : -1, handle ? handle->format : -1);
        }
        if (ok) {
            void* output{};
            ok = napi_create_arraybuffer(env, Width * Height * 3, &output, &value) == napi_ok;
            if (ok) {
                const bool bgra = handle->format == NATIVEBUFFER_PIXEL_FMT_BGRA_8888;
                auto* out = static_cast<uint8_t*>(output);
                for (int y = 0; y < Height; ++y) {
                    const auto* row = static_cast<const uint8_t*>(mapped) + y * handle->stride;
                    for (int x = 0; x < Width; ++x) {
                        *out++ = row[4 * x + (bgra ? 2 : 0)];
                        *out++ = row[4 * x + 1];
                        *out++ = row[4 * x + (bgra ? 0 : 2)];
                    }
                }
            }
            ok = !OH_NativeBuffer_Unmap(native) && ok;
        }
        OH_NativeWindow_NativeObjectUnreference(buffer);
    } else {
        ok = false;
    }
    const int released = OH_NativeImage_ReleaseNativeWindowBuffer(image, buffer, fence);
    if (ok && released == NATIVE_ERROR_BUFFER_NOT_IN_CACHE) {
        napi_get_null(env, &value);
        return value;
    }
    if (released || !ok) {
        std::fprintf(stderr, "frame_poll=%d flags=%d ref=%d release=%d\n", ready, completion.revents,
                     reference, released);
        napi_throw_error(env, nullptr, "Unable to read game frame");
        return nullptr;
    }
    return value;
}

napi_value Init(napi_env env, napi_value exports) {
    OH_NativeImage* image = OH_ConsumerSurface_Create();
    uint64_t id{};
    napi_value value{};
    if (!image || OH_ConsumerSurface_SetDefaultSize(image, Width, Height) != 0 ||
        OH_ConsumerSurface_SetDefaultUsage(image, NATIVEBUFFER_USAGE_CPU_READ |
                                                   NATIVEBUFFER_USAGE_HW_RENDER) != 0 ||
        OH_NativeImage_GetSurfaceId(image, &id) != 0 ||
        napi_create_bigint_uint64(env, id, &value) != napi_ok ||
        napi_set_named_property(env, exports, "id", value) != napi_ok ||
        napi_create_function(env, "sample", NAPI_AUTO_LENGTH, Sample<true>, image, &value) != napi_ok ||
        napi_set_named_property(env, exports, "sample", value) != napi_ok ||
        napi_create_function(env, "drain", NAPI_AUTO_LENGTH, Sample<false>, image, &value) != napi_ok ||
        napi_set_named_property(env, exports, "drain", value) != napi_ok ||
        napi_add_env_cleanup_hook(env, Release, image) != napi_ok) {
        if (image) {
            Release(image);
        }
        napi_throw_error(env, nullptr, "Failed to create a consumer surface");
        return nullptr;
    }
    return exports;
}

napi_module module{1, 0, nullptr, Init, "consumer", nullptr, {nullptr}};

__attribute__((constructor)) void Register() {
    napi_module_register(&module);
}

}
