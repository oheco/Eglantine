#pragma once

#include <cstdint>
#include <dlfcn.h>
#include <hilog/log.h>
#include <native_window/external_window.h>

namespace Eglantine {

class WindowFrame {
public:
    WindowFrame(uint64_t surface_id, uint32_t width_, uint32_t height_)
        : width{width_}, height{height_} {
        if (OH_NativeWindow_CreateNativeWindowFromSurfaceId(surface_id, &window) != 0) {
            window = nullptr;
        }
    }

    ~WindowFrame() {
        if (window) {
            OH_NativeWindow_DestroyNativeWindow(window);
        }
    }

    WindowFrame(const WindowFrame&) = delete;
    WindowFrame& operator=(const WindowFrame&) = delete;

    OHNativeWindow* GetWindow() const {
        return window;
    }

    int Present() const {
        if (!window) {
            return -103;
        }
        void* library = dlopen("libeglantine_presenter.so", RTLD_NOW | RTLD_LOCAL);
        if (!library) {
            OH_LOG_Print(LOG_APP, LOG_ERROR, 0, "Eglantine", "dlopen: %{public}s", dlerror());
            return -101;
        }
        using PresentFrame = int (*)(void*, uint32_t, uint32_t);
        const auto present = reinterpret_cast<PresentFrame>(dlsym(library, "eglantine_present"));
        const int result = present ? present(window, width, height) : -102;
        dlclose(library);
        return result;
    }

private:
    OHNativeWindow* window{};
    uint32_t width;
    uint32_t height;
};

}
