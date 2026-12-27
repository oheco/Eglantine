#include <atomic>
#include <cerrno>
#include <fcntl.h>
#include <iterator>
#include <memory>
#include <string>
#include <vector>
#include <napi/native_api.h>
#include <sys/mman.h>
#include <unistd.h>

#include "core_api.h"
#include "keyboard.h"
#include "keyboard_port.h"
#include "window_frame.h"

#ifdef EGLANTINE_PACKAGED_DEMO
extern "C" const unsigned char eglantine_demo_start[];
extern "C" const unsigned char eglantine_demo_end[];
#endif

namespace {

void* CoreModule() {
    static void* const library = dlopen("libeglantine_core.so", RTLD_NOW | RTLD_LOCAL);
    return library;
}

class PortDevice;

struct RenderTask {
    RenderTask(uint64_t id, uint32_t width_, uint32_t height_)
        : frame{id, width_, height_}, width{width_}, height{height_} {}

    ~RenderTask() {
        if (program >= 0) {
            close(program);
        }
        if (metadata >= 0) {
            close(metadata);
        }
    }

    Eglantine::WindowFrame frame;
    napi_async_work work{};
    napi_deferred completion{};
    int result{-104};
    std::shared_ptr<PortDevice> device;
    std::string files;
    std::string cache;
    uint32_t width{};
    uint32_t height{};
    uint64_t generation{};
    int program{-1};
    int metadata{-1};
    std::string game;
    uint32_t volume{};
    bool docked{};
    bool linear{};
    bool active{};
    uint32_t options{Eglantine::DefaultOptions};
};

void Execute(napi_env, void* data);
void ReleaseGame(RenderTask& task);

void Complete(napi_env env, napi_status status, void* data) {
    const std::unique_ptr<RenderTask> task{static_cast<RenderTask*>(data)};
    const int result = status == napi_ok ? task->result : -104;
    ReleaseGame(*task);
    OH_LOG_Print(LOG_APP, result == 0 ? LOG_INFO : LOG_ERROR, 0, "Eglantine",
                 "Window frame result: %{public}d", result);
    napi_value value{};
    napi_create_int32(env, result, &value);
    napi_resolve_deferred(env, task->completion, value);
    napi_delete_async_work(env, task->work);
}

bool ReadExtent(napi_env env, napi_value value, uint32_t& result) {
    double size{};
    return napi_get_value_double(env, value, &size) == napi_ok &&
           napi_get_value_uint32(env, value, &result) == napi_ok && result >= 1 &&
           result <= 8192 && result == size;
}

napi_value Queue(napi_env env, std::unique_ptr<RenderTask> task) {
    napi_value name{}, promise{};
    const auto* operation = !task->game.empty() ? "Eglantine.runGame"
                            : task->program >= 0 ? "Eglantine.runHomebrew"
                            : task->device ? "Eglantine.runClock" : "Eglantine.present";
    if (napi_create_string_utf8(env, operation, NAPI_AUTO_LENGTH, &name) != napi_ok ||
        napi_create_async_work(env, nullptr, name, Execute, Complete, task.get(), &task->work) != napi_ok ||
        napi_create_promise(env, &task->completion, &promise) != napi_ok) {
        if (task->work) {
            napi_delete_async_work(env, task->work);
        }
        ReleaseGame(*task);
        napi_throw_error(env, nullptr, "Unable to create the frame task");
        return nullptr;
    }
    auto* queued = task.release();
    if (napi_queue_async_work(env, queued->work) != napi_ok) {
        Complete(env, napi_generic_failure, queued);
    }
    return promise;
}

constexpr napi_type_tag KeyboardTag{0x79990f404f614af2, 0x879a2c6e7c1bec75};

class PortDevice {
public:
    PortDevice() {
        if (library) {
            const auto create = reinterpret_cast<Eglantine::CreateKeyboardPort>(
                dlsym(library.get(), "eglantine_keyboard_v1"));
            if (create) {
                port = create();
            }
        }
    }

    ~PortDevice() {
        if (port.device) {
            port.destroy(port.device);
        }
    }

    void PressKey(int scan) {
        if (port.device) {
            port.set(port.device, scan, true);
        }
    }

    void ReleaseKey(int scan) {
        if (port.device) {
            port.set(port.device, scan, false);
        }
    }

    int Read(int scan) const {
        return port.device && scan ? static_cast<int>(port.get(port.device, scan)) : -1;
    }

    std::atomic<uint64_t> generation{};
    std::atomic<bool> paused{};
    std::atomic<uint32_t> frames{};
    std::atomic<uint64_t> extent{};
    std::atomic<int> state{};
    std::atomic<uint32_t> execution{};
    std::atomic<uint32_t> stage{};
    std::atomic<uint32_t> shader_done{};
    std::atomic<uint32_t> shader_total{};

private:
    const std::unique_ptr<void, decltype(&dlclose)> library{
        dlopen("libeglantine_presenter.so", RTLD_NOW | RTLD_LOCAL), dlclose};
    Eglantine::KeyboardPort port{};
};

void ReleaseGame(RenderTask& task) {
    if (task.active) {
        task.device->paused.store(false);
        task.device->execution.store(0);
        task.device->stage.store(0);
        task.device->state.store(0);
        task.active = false;
    }
}

struct KeyboardWindow {
    KeyboardWindow() {
        keyboard.Attach(device);
    }

    ~KeyboardWindow() {
        ++device->generation;
    }

    std::shared_ptr<PortDevice> device = std::make_shared<PortDevice>();
    Eglantine::WindowKeyboard keyboard;
};

int CheckCodePages() {
    const long length = sysconf(_SC_PAGESIZE);
    if (length <= 0) {
        return -107;
    }
    constexpr int writable = PROT_READ | PROT_WRITE;
    void* page = mmap(nullptr, length, writable, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (page == MAP_FAILED) {
        return -107;
    }
    int status{};
    if (mprotect(page, length, PROT_READ | PROT_EXEC) != 0) {
        status = -2000 - errno;
    } else if (mprotect(page, length, writable) != 0) {
        status = -3000 - errno;
    }
    munmap(page, length);
    return status;
}

void Execute(napi_env, void* data) {
    auto& task = *static_cast<RenderTask*>(data);
    if (!task.game.empty() && !task.active) {
        task.result = 8;
        return;
    }
    if (const int error = CheckCodePages()) {
        task.result = error;
        return;
    }
    if (!task.device) {
        task.result = task.frame.Present();
        return;
    }
    if (!task.frame.GetWindow()) {
        task.result = -103;
        return;
    }
    void* const library = CoreModule();
    if (!library) {
        task.result = -105;
        return;
    }
    const Eglantine::ClockHost host{
        task.frame.GetWindow(), task.width, task.height, task.files.c_str(), task.cache.c_str(),
        &task,
        [](const void* input, int scan) {
            return static_cast<const RenderTask*>(input)->device->Read(scan);
        },
        [](const void* input) {
            const auto& job = *static_cast<const RenderTask*>(input);
            return job.device->generation.load() != job.generation;
        },
    };
    if (!task.game.empty()) {
        const auto run = reinterpret_cast<Eglantine::RunGameFn>(dlsym(library, "eglantine_run_game_v3"));
        Eglantine::GameSession game{
            task.game.c_str(), nullptr, 0, task.volume, task.docked, task.linear,
            [](const void* input) {
                return static_cast<const RenderTask*>(input)->device->paused.load();
            },
            [](const void* input, int state) {
                static_cast<const RenderTask*>(input)->device->state.store(state);
            },
            [](const void* input) { ++static_cast<const RenderTask*>(input)->device->frames; },
            [](const void* input) {
                return static_cast<const RenderTask*>(input)->device->extent.load();
            },
            task.options,
            [](const void* input, Eglantine::Startup stage, uint32_t current, uint32_t total) {
                auto& device = *static_cast<const RenderTask*>(input)->device;
                if (stage == Eglantine::Startup::Shaders) {
                    device.shader_total.store(total);
                    device.shader_done.store(current);
                }
                device.stage.store(static_cast<uint32_t>(stage));
            },
            [](const void* input, Eglantine::Execution mode) {
                static_cast<const RenderTask*>(input)->device->execution.store(static_cast<uint32_t>(mode));
            },
        };
#ifdef EGLANTINE_PACKAGED_DEMO
        if (task.game == "demo") {
            game.demo = eglantine_demo_start;
            game.demo_size = reinterpret_cast<uintptr_t>(eglantine_demo_end) -
                             reinterpret_cast<uintptr_t>(eglantine_demo_start);
        }
#endif
        task.result = run ? run(&host, &game) : -106;
    } else if (task.program >= 0) {
        const auto run = reinterpret_cast<Eglantine::RunHomebrewFn>(
            dlsym(library, "eglantine_run_homebrew_v1"));
        task.result = run ? run(&host, task.program, task.metadata) : -106;
    } else {
        const auto run = reinterpret_cast<Eglantine::RunClock>(
            dlsym(library, "eglantine_boot_clock_v1"));
        task.result = run ? run(&host) : -106;
    }
}

bool ReadString(napi_env env, napi_value value, std::string& path, size_t maximum) {
    size_t bytes{};
    if (napi_get_value_string_utf8(env, value, nullptr, 0, &bytes) != napi_ok || bytes > maximum) {
        return false;
    }
    path.resize(bytes);
    size_t written{};
    return napi_get_value_string_utf8(env, value, path.data(), bytes + 1, &written) == napi_ok &&
           written == bytes && path.find('\0') == std::string::npos;
}

bool ReadDirectory(napi_env env, napi_value value, std::string& path) {
    return ReadString(env, value, path, 1024) && path.size() >= 2 && path.front() == '/';
}

bool DuplicateInput(napi_env env, napi_value value, int& copy, bool optional) {
    double exact{};
    int32_t fd{};
    if (napi_get_value_double(env, value, &exact) != napi_ok ||
        napi_get_value_int32(env, value, &fd) != napi_ok || exact != fd) {
        return false;
    }
    if (optional && fd == -1) {
        return true;
    }
    if (fd < 3 || (fcntl(fd, F_GETFL) & O_ACCMODE) != O_RDONLY) {
        return false;
    }
    copy = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    return copy >= 0;
}

enum class Action { Present, Clock, Homebrew, Game };

napi_value Submit(napi_env env, napi_callback_info info, Action action) {
    size_t count{12};
    napi_value args[12]{};
    const size_t expected = action == Action::Game ? 10 : action == Action::Homebrew ? 8 :
                            action == Action::Clock ? 6 : 3;
    uint64_t id{};
    bool lossless{};
    uint32_t width{}, height{};
    if (napi_get_cb_info(env, info, &count, args, nullptr, nullptr) != napi_ok ||
        (count != expected && !(action == Action::Game && count == 11)) ||
        napi_get_value_bigint_uint64(env, args[0], &id, &lossless) != napi_ok || !lossless ||
        !ReadExtent(env, args[1], width) || !ReadExtent(env, args[2], height)) {
        napi_throw_type_error(env, nullptr, "Invalid XComponent surface or extent");
        return nullptr;
    }
    auto task = std::make_unique<RenderTask>(id, width, height);
    if (action != Action::Present) {
        bool tagged{};
        void* data{};
        if (!ReadDirectory(env, args[3], task->files) || !ReadDirectory(env, args[4], task->cache) ||
            task->files == task->cache ||
            napi_check_object_type_tag(env, args[5], &KeyboardTag, &tagged) != napi_ok || !tagged ||
            napi_unwrap(env, args[5], &data) != napi_ok || !data) {
            napi_throw_type_error(env, nullptr, "Invalid application directories or keyboard");
            return nullptr;
        }
        task->device = static_cast<KeyboardWindow*>(data)->device;
        task->generation = task->device->generation.load();
    }
    if (action == Action::Homebrew &&
        (!DuplicateInput(env, args[6], task->program, false) ||
         !DuplicateInput(env, args[7], task->metadata, true))) {
        napi_throw_type_error(env, nullptr, "Invalid read-only program or metadata descriptor");
        return nullptr;
    }
    if (action == Action::Game) {
        double volume{};
        double options{};
        if (!ReadString(env, args[6], task->game, 32) || task->game.empty() ||
            (count == 11 && (napi_get_value_double(env, args[10], &options) != napi_ok ||
                             napi_get_value_uint32(env, args[10], &task->options) != napi_ok ||
                             options != task->options || !Eglantine::ValidOptions(task->options))) ||
            napi_get_value_double(env, args[7], &volume) != napi_ok ||
            napi_get_value_uint32(env, args[7], &task->volume) != napi_ok ||
            volume != task->volume || task->volume > 100 ||
            napi_get_value_bool(env, args[8], &task->docked) != napi_ok ||
            napi_get_value_bool(env, args[9], &task->linear) != napi_ok) {
            napi_throw_type_error(env, nullptr, "Invalid library game or playback settings");
            return nullptr;
        }
        int idle{};
        task->active = task->device->state.compare_exchange_strong(idle, 1);
        if (task->active) {
            task->device->frames.store(0);
            task->device->shader_done.store(0);
            task->device->shader_total.store(0);
            task->device->stage.store(static_cast<uint32_t>(Eglantine::Startup::Checking));
            task->device->extent.store((uint64_t{width} << 32) | height);
            task->device->paused.store(false);
        }
    }
    return Queue(env, std::move(task));
}

napi_value Present(napi_env env, napi_callback_info info) {
    return Submit(env, info, Action::Present);
}

napi_value RunClock(napi_env env, napi_callback_info info) {
    return Submit(env, info, Action::Clock);
}

napi_value RunHomebrew(napi_env env, napi_callback_info info) {
    return Submit(env, info, Action::Homebrew);
}

napi_value RunGame(napi_env env, napi_callback_info info) {
    return Submit(env, info, Action::Game);
}

struct LibraryTask {
    std::string files;
    std::string action;
    std::string id;
    std::vector<std::string> names;
    std::vector<int> descriptors;
    std::string result;
    napi_async_work work{};
    napi_deferred completion{};
    int status{-105};

    ~LibraryTask() {
        for (const int fd : descriptors) {
            if (fd >= 0) {
                close(fd);
            }
        }
    }
};

void LibraryExecute(napi_env, void* data) {
    auto& task = *static_cast<LibraryTask*>(data);
    void* library = CoreModule();
    if (!library) {
        return;
    }
    const auto manage = reinterpret_cast<Eglantine::LibraryFn>(dlsym(library, "eglantine_library_v1"));
    if (!manage) {
        task.status = -106;
        return;
    }
    const char* names[32]{};
    for (size_t i = 0; i < task.names.size(); ++i) {
        names[i] = task.names[i].c_str();
    }
    task.status = manage(task.files.c_str(), task.action.c_str(), task.id.c_str(), names,
                         task.descriptors.data(), task.descriptors.size(),
                         [](void* opaque, const char* result, size_t bytes) {
                             static_cast<LibraryTask*>(opaque)->result.assign(result, bytes);
                         }, &task);
}

void LibraryComplete(napi_env env, napi_status status, void* data) {
    const std::unique_ptr<LibraryTask> task{static_cast<LibraryTask*>(data)};
    if (status != napi_ok || task->status || task->result.empty()) {
        task->result = "{\"code\":" + std::to_string(task->status ? task->status : 18) +
                       ",\"message\":\"\",\"id\":\"\",\"games\":[]}";
    }
    napi_value value{};
    napi_create_string_utf8(env, task->result.data(), task->result.size(), &value);
    napi_resolve_deferred(env, task->completion, value);
    napi_delete_async_work(env, task->work);
}

napi_value Library(napi_env env, napi_callback_info info) {
    size_t count{6};
    napi_value args[6]{};
    auto task = std::make_unique<LibraryTask>();
    uint32_t names{}, handles{};
    if (napi_get_cb_info(env, info, &count, args, nullptr, nullptr) != napi_ok || count != 5 ||
        !ReadDirectory(env, args[0], task->files) || !ReadString(env, args[1], task->action, 16) ||
        !ReadString(env, args[2], task->id, 32) ||
        napi_get_array_length(env, args[3], &names) != napi_ok ||
        napi_get_array_length(env, args[4], &handles) != napi_ok || handles != names || names > 32 ||
        (task->action != "list" && task->action != "add" && task->action != "remove") ||
        (task->action == "add") != (names > 0) || (task->action == "remove") != !task->id.empty()) {
        napi_throw_type_error(env, nullptr, "Invalid library request");
        return nullptr;
    }
    task->names.resize(names);
    task->descriptors.resize(names, -1);
    for (uint32_t i = 0; i < names; ++i) {
        napi_value name{}, fd{};
        if (napi_get_element(env, args[3], i, &name) != napi_ok ||
            napi_get_element(env, args[4], i, &fd) != napi_ok ||
            !ReadString(env, name, task->names[i], 255) || task->names[i].empty() ||
            !DuplicateInput(env, fd, task->descriptors[i], false)) {
            napi_throw_type_error(env, nullptr, "Invalid game file or read-only descriptor");
            return nullptr;
        }
    }
    napi_value name{}, promise{};
    if (napi_create_string_utf8(env, "Eglantine.library", NAPI_AUTO_LENGTH, &name) != napi_ok ||
        napi_create_async_work(env, nullptr, name, LibraryExecute, LibraryComplete, task.get(),
                               &task->work) != napi_ok ||
        napi_create_promise(env, &task->completion, &promise) != napi_ok) {
        if (task->work) {
            napi_delete_async_work(env, task->work);
        }
        napi_throw_error(env, nullptr, "Unable to create library task");
        return nullptr;
    }
    auto* queued = task.release();
    if (napi_queue_async_work(env, queued->work) != napi_ok) {
        LibraryComplete(env, napi_generic_failure, queued);
    }
    return promise;
}

KeyboardWindow* GetKeyboard(napi_env env, napi_callback_info info, size_t count, napi_value* args) {
    napi_value self{};
    size_t argc{count};
    bool tagged{};
    void* data{};
    if (napi_get_cb_info(env, info, &argc, args, &self, nullptr) != napi_ok || argc != count ||
        napi_check_object_type_tag(env, self, &KeyboardTag, &tagged) != napi_ok || !tagged ||
        napi_unwrap(env, self, &data) != napi_ok) {
        return nullptr;
    }
    return static_cast<KeyboardWindow*>(data);
}

napi_value CancelClock(napi_env env, napi_callback_info info) {
    auto* window = GetKeyboard(env, info, 0, nullptr);
    if (!window) {
        napi_throw_type_error(env, nullptr, "Expected a keyboard");
        return nullptr;
    }
    ++window->device->generation;
    napi_value result{};
    napi_get_undefined(env, &result);
    return result;
}

napi_value SetFocused(napi_env env, napi_callback_info info) {
    napi_value arg{}, result{};
    auto* keyboard = GetKeyboard(env, info, 1, &arg);
    bool focused{};
    if (!keyboard || napi_get_value_bool(env, arg, &focused) != napi_ok) {
        napi_throw_type_error(env, nullptr, "Expected keyboard focus state");
        return nullptr;
    }
    keyboard->keyboard.SetFocused(focused);
    napi_get_undefined(env, &result);
    return result;
}

napi_value KeyEvent(napi_env env, napi_callback_info info) {
    napi_value args[2]{}, result{};
    auto* keyboard = GetKeyboard(env, info, 2, args);
    double raw{};
    int32_t code{};
    bool down{};
    if (!keyboard || napi_get_value_double(env, args[0], &raw) != napi_ok ||
        napi_get_value_int32(env, args[0], &code) != napi_ok || code != raw ||
        napi_get_value_bool(env, args[1], &down) != napi_ok) {
        napi_throw_type_error(env, nullptr, "Expected a physical key code and down state");
        return nullptr;
    }
    napi_create_int32(env, keyboard->keyboard.KeyEvent(code, down), &result);
    return result;
}

napi_value ReadButton(napi_env env, napi_callback_info info) {
    napi_value arg{}, result{};
    const auto* window = GetKeyboard(env, info, 1, &arg);
    double raw{};
    int32_t code{};
    if (!window || napi_get_value_double(env, arg, &raw) != napi_ok ||
        napi_get_value_int32(env, arg, &code) != napi_ok || code != raw) {
        napi_throw_type_error(env, nullptr, "Expected a physical key code");
        return nullptr;
    }
    napi_create_int32(env, window->device->Read(Eglantine::SdlScancode(code)), &result);
    return result;
}

napi_value PressedCount(napi_env env, napi_callback_info info) {
    auto* keyboard = GetKeyboard(env, info, 0, nullptr);
    if (!keyboard) {
        napi_throw_type_error(env, nullptr, "Expected a keyboard");
        return nullptr;
    }
    napi_value result{};
    napi_create_int32(env, keyboard->keyboard.PressedCount(), &result);
    return result;
}

napi_value SetPaused(napi_env env, napi_callback_info info) {
    napi_value arg{}, result{};
    auto* keyboard = GetKeyboard(env, info, 1, &arg);
    bool paused{};
    if (!keyboard || napi_get_value_bool(env, arg, &paused) != napi_ok) {
        napi_throw_type_error(env, nullptr, "Expected a boolean pause state");
        return nullptr;
    }
    keyboard->device->paused.store(paused);
    napi_get_undefined(env, &result);
    return result;
}

napi_value Resize(napi_env env, napi_callback_info info) {
    napi_value args[2]{}, result{};
    auto* keyboard = GetKeyboard(env, info, 2, args);
    uint32_t width{}, height{};
    if (!keyboard || !ReadExtent(env, args[0], width) || !ReadExtent(env, args[1], height)) {
        napi_throw_type_error(env, nullptr, "Invalid surface extent");
        return nullptr;
    }
    keyboard->device->extent.store((uint64_t{width} << 32) | height);
    napi_get_undefined(env, &result);
    return result;
}

template <auto Member>
napi_value GameValue(napi_env env, napi_callback_info info) {
    const auto* keyboard = GetKeyboard(env, info, 0, nullptr);
    if (!keyboard) {
        napi_throw_type_error(env, nullptr, "Expected a keyboard");
        return nullptr;
    }
    napi_value result{};
    const auto& device = *keyboard->device;
    napi_create_uint32(env, (device.*Member).load(), &result);
    return result;
}

void DeleteKeyboard(napi_env, void* data, void*) {
    delete static_cast<KeyboardWindow*>(data);
}

napi_value CreateKeyboard(napi_env env, napi_callback_info) {
    auto keyboard = std::make_unique<KeyboardWindow>();
    napi_value object{};
    const napi_property_descriptor methods[] = {
        {"setFocused", nullptr, SetFocused, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"keyEvent", nullptr, KeyEvent, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"readButton", nullptr, ReadButton, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"cancelClock", nullptr, CancelClock, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"pressedCount", nullptr, PressedCount, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"setPaused", nullptr, SetPaused, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"frameCount", nullptr, GameValue<&PortDevice::frames>, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"resize", nullptr, Resize, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"gameState", nullptr, GameValue<&PortDevice::state>, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"executionMode", nullptr, GameValue<&PortDevice::execution>, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"startupStage", nullptr, GameValue<&PortDevice::stage>, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"shaderDone", nullptr, GameValue<&PortDevice::shader_done>, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"shaderTotal", nullptr, GameValue<&PortDevice::shader_total>, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    if (napi_create_object(env, &object) != napi_ok ||
        napi_type_tag_object(env, object, &KeyboardTag) != napi_ok ||
        napi_define_properties(env, object, std::size(methods), methods) != napi_ok ||
        napi_wrap(env, object, keyboard.get(), DeleteKeyboard, nullptr, nullptr) != napi_ok) {
        napi_throw_error(env, nullptr, "Unable to initialize the window keyboard");
        return nullptr;
    }
    keyboard.release();
    return object;
}

napi_value Init(napi_env env, napi_value exports) {
#ifdef EGLANTINE_PACKAGED_CORE
    constexpr bool has_core = true;
#else
    constexpr bool has_core = false;
#endif
#ifdef EGLANTINE_PACKAGED_DEMO
    constexpr bool has_demo = true;
#else
    constexpr bool has_demo = false;
#endif
    napi_value available{}, demo{};
    const napi_property_descriptor methods[] = {
        {"present", nullptr, Present, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"runClock", nullptr, RunClock, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"runHomebrew", nullptr, RunHomebrew, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"runGame", nullptr, RunGame, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"library", nullptr, Library, nullptr, nullptr, nullptr, napi_default, nullptr},
        {"createKeyboard", nullptr, CreateKeyboard, nullptr, nullptr, nullptr, napi_default, nullptr},
    };
    if (napi_get_boolean(env, has_core, &available) != napi_ok ||
        napi_set_named_property(env, exports, "hasCore", available) != napi_ok ||
        napi_get_boolean(env, has_demo, &demo) != napi_ok ||
        napi_set_named_property(env, exports, "hasDemo", demo) != napi_ok ||
        napi_define_properties(env, exports, std::size(methods), methods) != napi_ok) {
        napi_throw_error(env, nullptr, "Unable to export Eglantine host methods");
        return nullptr;
    }
    return exports;
}

napi_module module{1, 0, nullptr, Init, "eglantine_host", nullptr, {nullptr}};

__attribute__((constructor)) void Register() {
    napi_module_register(&module);
}

}
