// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <exception>
#include <memory>
#include <mutex>
#include <thread>
#include "audio_core/audio_core.h"
#include "audio_core/sink/ohaudio_sink.h"
#include "audio_core/sink/sink_details.h"
#include "common/cpu_features.h"
#include "common/fs/path_util.h"
#include "common/logging.h"
#include "common/scope_exit.h"
#include "common/settings.h"
#ifdef HAS_NCE
#include "core/arm/nce/arm_nce.h"
#endif
#include "core/core.h"
#include "core/cpu_manager.h"
#include "core/device_memory.h"
#include "core/file_sys/registered_cache.h"
#include "core/file_sys/vfs/vfs_real.h"
#include "core/frontend/emu_window.h"
#include "core/frontend/framebuffer_layout.h"
#include "core/frontend/graphics_context.h"
#include "core/hle/kernel/board/nintendo/nx/k_system_control.h"
#include "core/hle/kernel/k_process.h"
#include "core/hle/service/am/applet_manager.h"
#include "core/hle/service/filesystem/filesystem.h"
#include "core/hle/service/nvdrv/nvdata.h"
#include "core/memory.h"
#include "hid_core/frontend/emulated_controller.h"
#include "hid_core/hid_core.h"
#include "input_common/drivers/keyboard.h"
#include "input_common/main.h"
#include "keyboard.h"
#include "network/network.h"
#include "ohos/clock_guest.h"
#include "ohos/clock_runner.h"
#include "ohos/frame_pacer.h"
#include "ohos/homebrew.h"
#include "video_core/framebuffer_config.h"
#include "video_core/gpu.h"
#include "video_core/host1x/host1x.h"
#include "video_core/rasterizer_interface.h"
#include "video_core/renderer_base.h"

namespace Eglantine {
namespace {

class StartupFrame {
public:
    bool Check(VideoCore::RendererBase& renderer, unsigned frames) {
        using Clock = std::chrono::steady_clock;
        const auto now = Clock::now();
        if (sample) {
            const auto outcome = sample->result.load();
            if (outcome == Result::Visible) {
                return frames > 0;
            }
            if (renderer.IsScreenshotPending() || (outcome == Result::Waiting && now < retry)) {
                return false;
            }
            sample.reset();
            retry = now + std::chrono::seconds{1};
        }
        if (now < retry || renderer.IsScreenshotPending()) {
            return false;
        }
        sample = std::make_shared<Sample>();
        retry = now + std::chrono::seconds{2};
        renderer.RequestScreenshot(
            sample->bgra.data(), [data = sample](bool) { data->Classify(); },
            Layout::DefaultFrameLayout(128, 72, Settings::AspectRatio::Stretch),
            Service::Nvnflinger::LayerStackId::Default,
            [data = sample](std::string) { data->result.store(Result::Dark); });
        return false;
    }

private:
    enum class Result { Waiting, Dark, Visible };
    struct Sample {
        std::array<u8, 128 * 72 * 4> bgra{};
        std::atomic<Result> result{Result::Waiting};

        void Classify() {
            unsigned lit{};
            for (std::size_t i = 0; i < bgra.size(); i += 4) {
                if (std::max({bgra[i], bgra[i + 1], bgra[i + 2]}) >= 24 && ++lit >= 4) {
                    result.store(Result::Visible);
                    return;
                }
            }
            result.store(Result::Dark);
        }
    };
    std::shared_ptr<Sample> sample;
    std::chrono::steady_clock::time_point retry{};
};

class NativeWindow final : public Core::Frontend::EmuWindow {
public:
    explicit NativeWindow(const ClockHost* host, const GameSession* game)
        : session{game}, input{host ? host->input : nullptr},
          pacer{game ? FrameLimit(game->options) : 0} {
        if (host) {
            window_info.type = Core::Frontend::WindowSystemType::OHOS;
            window_info.render_surface = host->window;
        }
        const u32 width = host ? host->width : 320;
        const u32 height = host ? host->height : 180;
        NotifyClientAreaSizeChanged({width, height});
        UpdateCurrentFramebufferLayout(width, height);
    }

    bool IsShown() const override {
        return window_info.render_surface != nullptr;
    }

    void RefreshSize() {
        const auto size = session->extent(input);
        if (size != previous_extent) {
            const auto width = static_cast<u32>(size >> 32);
            const auto height = static_cast<u32>(size);
            NotifyClientAreaSizeChanged({width, height});
            UpdateCurrentFramebufferLayout(width, height);
            previous_extent = size;
        }
    }

    void OnFrameDisplayed() override {
        ++frames;
        if (session) {
            session->frame(input);
            pacer.AfterPresent();
        }
    }

    void SetPacingPaused(bool paused) {
        pacer.SetPaused(paused);
    }

    std::atomic_uint frames{};

    std::unique_ptr<Core::Frontend::GraphicsContext> CreateSharedContext() const override {
        return std::make_unique<Core::Frontend::GraphicsContext>();
    }

private:
    const GameSession* session;
    const void* input;
    FramePacer pacer;
    u64 previous_extent{};
};

bool CompositeClock(Core::System& system, Kernel::KProcess& process, const NativeWindow& window,
                    const std::function<bool()>& check_frame) {
    constexpr size_t size = 0x4000;
    auto& mm = system.Host1x().MemoryManager();
    const auto asid = mm.RegisterProcess(&process.GetMemory());
    SCOPE_EXIT { mm.UnregisterProcess(asid); };
    const auto address = mm.Allocate(size);
    if (!address) {
        return false;
    }
    SCOPE_EXIT { mm.Free(address, size); };
    mm.Map(address, GetInteger(process.GetEntryPoint()) + 0x3000, size, asid, true);
    SCOPE_EXIT { mm.Unmap(address, size); };
    std::array<u8, size> pixels{};
    mm.ReadBlockUnsafe(address, pixels.data(), pixels.size());
    std::printf("clock_framebuffer contiguous=%d\n", mm.GetSpan(address, size) != nullptr);
    for (size_t i = 0; i < size; i += 4) {
        const bool red = i < size / 2;
        if (pixels[i] != (red ? 255 : 0) || pixels[i + 1] != (red ? 0 : 255) ||
            pixels[i + 2] != 0 || pixels[i + 3] != 255) {
            std::fprintf(stderr, "clock_frame=FAIL guest pixel at %zu\n", i);
            return false;
        }
    }
    const unsigned before = window.frames.load();
    const Tegra::FramebufferConfig frame{.address = address,
                                          .width = 32,
                                          .height = 18,
                                          .stride = 32,
                                          .pixel_format = Service::android::PixelFormat::Rgba8888,
                                          .crop_rect = {0, 0, 32, 18}};
    system.GPU().RequestComposite({frame}, {});
    system.GPU().WaitForComposite();
    const bool submitted = window.frames.load() > before;
    std::printf("clock_composite=%s source=32x18\n", submitted ? "PASS" : "FAIL");
    return submitted && (!check_frame || check_frame());
}

constexpr std::array ControllerKeys{
    KEYCODE_H, KEYCODE_G, KEYCODE_T, KEYCODE_F, KEYCODE_Z, KEYCODE_N, KEYCODE_Q, KEYCODE_U,
    KEYCODE_E, KEYCODE_O, KEYCODE_EQUALS, KEYCODE_MINUS,
    KEYCODE_DPAD_LEFT, KEYCODE_DPAD_UP, KEYCODE_DPAD_RIGHT, KEYCODE_DPAD_DOWN,
};
static_assert(ControllerKeys.size() == Settings::NativeButton::DDown + 1);

void ConfigurePlayer() {
    auto& player = Settings::values.players.GetValue().front();
    player.connected = true;
    player.controller_type = Settings::ControllerType::ProController;
    for (std::size_t index = 0; index < ControllerKeys.size(); ++index) {
        player.buttons[index] = InputCommon::GenerateKeyboardParam(SdlScancode(ControllerKeys[index]));
    }
    const auto stick = [](int up, int down, int left, int right) {
        return InputCommon::GenerateAnalogParamFromKeys(SdlScancode(up), SdlScancode(down),
                                                       SdlScancode(left), SdlScancode(right),
                                                       SdlScancode(KEYCODE_SPACE), 0.5f);
    };
    player.analogs[Settings::NativeAnalog::LStick] = stick(KEYCODE_W, KEYCODE_S, KEYCODE_A, KEYCODE_D);
    player.analogs[Settings::NativeAnalog::RStick] = stick(KEYCODE_I, KEYCODE_K, KEYCODE_J, KEYCODE_L);
}

bool CheckController(InputCommon::Keyboard& keyboard, const Core::HID::EmulatedController& player) {
    for (std::size_t index = 0; index < ControllerKeys.size(); ++index) {
        const auto scan = SdlScancode(ControllerKeys[index]);
        keyboard.PressKey(scan);
        const auto buttons = static_cast<u64>(player.GetNpadButtons().raw);
        keyboard.ReleaseKey(scan);
        if ((buttons & 0xffff) != (1ULL << index) ||
            (static_cast<u64>(player.GetNpadButtons().raw) & 0xffff) != 0) {
            return false;
        }
    }
    keyboard.PressKey(SdlScancode(KEYCODE_H));
    keyboard.PressKey(SdlScancode(KEYCODE_DPAD_UP));
    const auto chord = player.GetNpadButtons();
    keyboard.ReleaseKey(SdlScancode(KEYCODE_H));
    const auto single = player.GetNpadButtons();
    keyboard.ReleaseKey(SdlScancode(KEYCODE_DPAD_UP));
    const auto clear = player.GetNpadButtons();
    return player.IsConnected() && chord.a && chord.up && !single.a && single.up && !clear.a &&
           !clear.up;
}

bool CheckAudio(Core::System& system) {
    using namespace AudioCore::Sink;
    const auto ids = GetSinkIDs();
    if (Settings::values.sink_id.GetValue() != Settings::AudioEngine::OHAudio ||
        std::find(ids.begin(), ids.end(), Settings::AudioEngine::OHAudio) == ids.end()) {
        return false;
    }
    auto& output = static_cast<OHAudioSink&>(system.AudioCore().GetOutputSink());
    auto* stream = output.AcquireSinkStream(system, 2, "Clock", StreamType::Out);
    if (!stream) {
        return false;
    }
    SCOPE_EXIT { output.CloseStream(stream); };
    constexpr u64 frames = 960;
    std::array<s16, frames * 2> silence{};
    SinkBuffer buffer{.frames = frames};
    stream->AppendBuffer(buffer, silence);
    stream->Start();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    while (stream->GetPlayedSampleCountForSaveState() < frames &&
           std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds{5});
    }
    stream->Stop();
    const auto device = output.GetCallbackFrames(stream);
    const auto played = stream->GetPlayedSampleCountForSaveState();
    std::printf("clock_audio device_frames=%llu played=%llu\n",
                static_cast<unsigned long long>(device), static_cast<unsigned long long>(played));
    return device >= frames && played == frames && stream->IsPaused() && stream->GetQueueSize() == 0;
}

void SyncKeys(const ClockHost& host, InputCommon::Keyboard& device, std::bitset<128>& held) {
    ForEachScancode([&](int scan) {
        const bool down = host.read_button(host.input, scan) == 1;
        if (held[scan] != down) {
            if (down) {
                device.PressKey(scan);
            } else {
                device.ReleaseKey(scan);
            }
            held[scan] = down;
        }
    });
}

int RunProgram(const Homebrew& program, const ClockHost* host, unsigned max_seconds,
               bool diagnostic, const std::function<bool()>& check_frame,
               const GameSession* game = nullptr, uint32_t cpu = 0) {
    const bool vulkan = host != nullptr;
    const bool interactive = host && host->input;
    const auto& [image, nx2] = program;
    const auto flags = game ? game->options : (DefaultOptions & ~CpuMask) | cpu;
    const bool multicore = (!diagnostic || cpu != 0) && (flags & Multicore) != 0;
    const bool request_native = (flags & NativeExecution) != 0;
    const bool request_direct = (flags & CpuMask) != 0;
    const bool disk_cache = game && (flags & ShaderCache) != 0;
    const bool async_shaders = (flags & AsyncShaders) != 0;
    const bool parallel_graphics = game && nx2 && (flags & ParallelGraphics) != 0;
    const auto resolution = (flags & ResolutionMask) >> 3;
    const auto target = game && nx2 ? static_cast<Settings::Nx2RenderTarget>(RenderTarget(flags))
                                    : Settings::Nx2RenderTarget::Legacy;
    if (game) {
        game->progress(host->input, Startup::Loading, 0, 0);
    }
    Common::FS::CreateEdenPaths();
    static std::once_flag initialized;
    std::call_once(initialized, [interactive] {
        const auto previous = std::get_terminate();
        Common::Log::Initialize();
        if (interactive) {
            std::set_terminate(previous);
        }
    });
    Common::Log::Start();
    SCOPE_EXIT { Common::Log::Stop(); };
    Settings::values.cpu_backend.SetValue(Settings::CpuBackend::Dynarmic);
    const bool previous_reactive = Settings::values.use_reactive_flushing.GetValue();
    Settings::values.cpuopt_fastmem.SetValue(request_direct);
    Settings::SetNceEnabled(false);
    SCOPE_EXIT {
        Settings::values.cpu_backend.SetValue(Settings::CpuBackend::Dynarmic);
        Settings::SetNceEnabled(false);
        Settings::values.cpuopt_fastmem.SetValue(false);
        Settings::values.use_reactive_flushing.SetValue(previous_reactive);
    };
    Settings::values.renderer_backend.SetValue(vulkan ? Settings::RendererBackend::Vulkan
                                                      : Settings::RendererBackend::Null);
    Settings::values.sink_id.SetValue(interactive ? Settings::AudioEngine::OHAudio
                                                 : Settings::AudioEngine::Null);
    Settings::values.enable_udp_controller.SetValue(false);
    Settings::values.udp_input_servers.SetValue("");
    Settings::values.current_user.SetValue(0);
    Settings::values.use_docked_mode.SetValue(game && game->docked ? Settings::ConsoleMode::Docked
                                                                   : Settings::ConsoleMode::Handheld);
    Settings::values.memory_layout_mode.SetValue(nx2 ? Settings::MemoryLayout::Memory_12Gb
                                                    : Settings::MemoryLayout::Memory_4Gb);
    Settings::values.use_multi_core.SetValue(multicore);
    Settings::values.use_asynchronous_gpu_emulation.SetValue(true);
    Settings::values.gpu_accuracy.SetValue(parallel_graphics ? Settings::GpuAccuracy::Low
                                                           : Settings::GpuAccuracy::High);
    Settings::UpdateGPUAccuracy();
    Settings::values.use_disk_shader_cache.SetValue(disk_cache);
    Settings::values.use_vulkan_driver_pipeline_cache.SetValue(disk_cache);
    Settings::values.use_asynchronous_shaders.SetValue(async_shaders);
    Settings::values.nx2_render_target.SetValue(target);
    Settings::values.resolution_setup.SetValue(
        !game || RenderTarget(flags) != 0 || resolution == 2 ? Settings::ResolutionSetup::Res1X :
        resolution == 1 ? Settings::ResolutionSetup::Res3_4X : Settings::ResolutionSetup::Res1_2X);
    Settings::UpdateRescalingInfo();
    Settings::values.volume.SetValue(game ? static_cast<u8>(game->volume) : 100);
    Settings::values.scaling_filter.SetValue(game && game->linear ? Settings::ScalingFilter::Bilinear
                                                                   : Settings::ScalingFilter::NearestNeighbor);
    Settings::values.anti_aliasing.SetValue(Settings::AntiAliasing::None);
    Settings::values.async_presentation.SetValue(false);
    if (!Network::Init()) {
        return 3;
    }
    SCOPE_EXIT { Network::Shutdown(); };
    std::condition_variable done;
    std::mutex mutex;
    bool exited{};
    InputCommon::InputSubsystem input;
    input.Initialize();
    SCOPE_EXIT { input.Shutdown(); };
    ConfigurePlayer();
    std::bitset<128> held;
    NativeWindow window{host, game};
    Core::System system;
    system.Initialize();
    const auto& arena = system.DeviceMemory().buffer;
    const bool direct = request_direct && Settings::IsFastmemEnabled() && arena.VirtualBasePointer();
#ifdef HAS_NCE
    if (request_native && direct && multicore && arena.VirtualSize() >= (1ULL << 36) &&
        arena.SupportsDirectExecution() &&
        Core::ArmNce::SupportsSignals()) {
        Settings::values.cpu_backend.SetValue(Settings::CpuBackend::Nce);
    }
#endif
    std::printf("cpu_request=%s arena=%d multicore=%d native_ready=%d window_gib=%zu\n",
                request_native ? "nce" : request_direct ? "fastmem" : "pages", direct, multicore,
                Settings::values.cpu_backend.GetValue() == Settings::CpuBackend::Nce,
                direct ? arena.VirtualSize() >> 30 : 0);
    std::fflush(stdout);
    system.ApplySettings();
    system.HIDCore().ReloadInputDevices();
    auto& player = *system.HIDCore().GetEmulatedControllerByIndex(0);
    if (diagnostic) {
        if (!CheckController(*input.GetKeyboard(), player)) {
            std::fprintf(stderr, "clock_hid=FAIL\n");
            return 10;
        }
        std::printf("clock_hid=PASS\n");
    }
    system.SetContentProvider(std::make_unique<FileSys::ContentProviderUnion>());
    system.SetFilesystem(std::make_shared<FileSys::RealVfsFilesystem>());
    system.GetFileSystemController().CreateFactories(*system.GetFilesystem());
    system.RegisterExitCallback([&] {
        std::scoped_lock lock{mutex};
        exited = true;
        done.notify_one();
    });
    Service::AM::FrontendAppletParameters params{.applet_id = Service::AM::AppletId::Application};
    const auto status = system.Load(window, image.string(), params);
    if (diagnostic && host && !host->window && status == Core::SystemResultStatus::ErrorVideoCore &&
        !system.IsPoweredOn() && !system.ApplicationProcess()) {
        std::puts("clock_missing_surface=REJECTED");
        return 0;
    }
    if (status != Core::SystemResultStatus::Success) {
        std::fprintf(stderr, "%s_load=FAIL status=%u\n", diagnostic ? "clock" : "homebrew",
                     static_cast<unsigned>(status));
        return 4;
    }
    SCOPE_EXIT {
        window.SetPacingPaused(true);
        system.ShutdownMainProcess();
    };
    if (system.DeviceMemory().buffer.MappingFailed()) {
        std::fprintf(stderr, "cpu_mapping=FAIL\n");
        return 19;
    }
    const auto* app = system.ApplicationProcess();
    const bool native = app && app->IsApplication() && Settings::IsNceEnabled();
    const bool mapped = app && app->GetPageTable().GetImpl().fastmem_arena;
    const auto execution = native ? Execution::Native : mapped ? Execution::Fastmem : Execution::Pages;
    if (native && parallel_graphics) {
        Settings::values.use_reactive_flushing.SetValue(false);
    }
    if (game) {
        game->execution(host->input, execution);
    }
    std::printf("cpu_backend=%s memory=%s\n", native ? "nce" : "dynarmic",
                native ? "native" : mapped ? "fastmem" : "pages");
    std::fflush(stdout);
    system.GPU().Start();
    system.GetCpuManager().OnGpuReady();
    if (interactive && host->cancelled(host->input)) {
        std::puts("guest_cancel=startup");
        return 7;
    }
    if (disk_cache && system.GetApplicationProcessProgramID() != 0) {
        std::stop_source stop;
        game->progress(host->input, Startup::Shaders, 0, 0);
        system.Renderer().ReadRasterizer()->LoadDiskResources(
            system.GetApplicationProcessProgramID(), stop.get_token(),
            [&](VideoCore::LoadCallbackStage phase, size_t current, size_t total) {
                if (phase == VideoCore::LoadCallbackStage::Build) {
                    game->progress(host->input, Startup::Shaders, static_cast<u32>(current),
                                   static_cast<u32>(total));
                }
                if (host->cancelled(host->input)) {
                    stop.request_stop();
                }
            });
        if (host->cancelled(host->input)) {
            return 7;
        }
    }
    if (!diagnostic) {
        if (Settings::CurrentProgramIsSwitch2() != nx2) {
            std::fprintf(stderr, "homebrew_load=FAIL platform mismatch\n");
            return 4;
        }
        std::printf("homebrew_load=PASS nx2=%d renderer=%s backing=%zu\n", nx2,
                    vulkan ? "vulkan" : "null", system.DeviceMemory().buffer.BackingSize());
        std::fflush(stdout);
    }
    if (interactive) {
        SyncKeys(*host, *input.GetKeyboard(), held);
    }
    StartupFrame startup;
    bool waiting_for_picture = game != nullptr;
    if (game) {
        game->progress(host->input, Startup::Waiting, 0, 0);
        startup.Check(system.Renderer(), 0);
    }
    system.Run();
    if (system.IsShuttingDown()) {
        std::fprintf(stderr, "guest_services=NOT_READY\n");
        return 4;
    }
    if (game) {
        game->set_state(host->input, 2);
        std::printf("game_ready nx2=%d volume=%u docked=%d linear=%d\n", nx2, game->volume,
                    game->docked, game->linear);
        std::printf("game_config multicore=%d resolution=%.2f disk=%d async=%d parallel_graphics=%d\n", system.IsMulticore(),
                    static_cast<double>(Settings::values.resolution_info.up_factor), disk_cache,
                    async_shaders, parallel_graphics);
        std::printf("frame_limit=%u\n", FrameLimit(flags));
        std::printf("game_display docked=%d target=%u\n", Settings::IsDockedMode(),
                    static_cast<unsigned>(Settings::values.nx2_render_target.GetValue()));
        std::fflush(stdout);
    }
    if (interactive && diagnostic) {
        const auto buttons = player.GetNpadButtons();
        std::printf("clock_hid_window a=%u up=%u\n", static_cast<unsigned>(buttons.a.Value()),
                    static_cast<unsigned>(buttons.up.Value()));
        if (held[SdlScancode(KEYCODE_H)] != static_cast<bool>(buttons.a) ||
            held[SdlScancode(KEYCODE_DPAD_UP)] != static_cast<bool>(buttons.up)) {
            system.Pause();
            return 10;
        }
    }
    const bool audio_ok = !diagnostic || !interactive || host->cancelled(host->input) ||
                          CheckAudio(system);
    std::unique_lock lock{mutex};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{max_seconds};
    while (!exited && std::chrono::steady_clock::now() < deadline) {
        if (mapped && system.DeviceMemory().buffer.MappingFailed()) {
            break;
        }
        if (interactive) {
            if (host->cancelled(host->input)) {
                break;
            }
            if (game) {
                window.RefreshSize();
            }
            const bool pause = game && game->paused(host->input);
            if (game && pause != system.IsPaused()) {
                lock.unlock();
                window.SetPacingPaused(pause);
                if (pause) {
                    input.GetKeyboard()->ReleaseAllKeys();
                    held.reset();
                    system.Pause();
                } else {
                    system.Run();
                }
                game->set_state(host->input, pause ? 3 : 2);
                lock.lock();
            }
            if (!pause) {
                SyncKeys(*host, *input.GetKeyboard(), held);
                if (waiting_for_picture && startup.Check(system.Renderer(), window.frames.load())) {
                    waiting_for_picture = false;
                    game->progress(host->input, Startup::Visible, 0, 0);
                }
            }
            done.wait_for(lock, std::chrono::milliseconds{8}, [&] { return exited; });
        } else {
            if (mapped) {
                done.wait_for(lock, std::chrono::milliseconds{100}, [&] { return exited; });
            } else {
                done.wait_until(lock, deadline, [&] { return exited; });
            }
        }
    }
    const bool finished = exited;
    lock.unlock();
    window.SetPacingPaused(true);
    if (game && !finished && !system.DeviceMemory().buffer.MappingFailed()) {
        input.GetKeyboard()->ReleaseAllKeys();
        if (system.IsPaused()) {
            system.Run();
        }
        system.SetExitRequested(true);
        system.GetAppletManager().RequestExit();
        std::unique_lock exit_lock{mutex};
        done.wait_for(exit_lock, std::chrono::milliseconds{750}, [&] { return exited; });
    }
    if (!system.IsPaused()) {
        system.Pause();
    }
    if (system.DeviceMemory().buffer.MappingFailed() || (native && system.IsStopRequested())) {
        std::fprintf(stderr, "cpu_execution=FAIL\n");
        return 19;
    }
    if (interactive) {
        input.GetKeyboard()->ReleaseAllKeys();
        if (host->cancelled(host->input)) {
            std::puts("guest_cancel=running");
            return 7;
        }
        if (!audio_ok) {
            return 12;
        }
    }
    if (!diagnostic) {
        std::printf("%s_exit=%s frames=%u\n", game ? "game" : "homebrew", finished ? "normal" : "timeout",
                    window.frames.load());
        return finished ? 0 : 124;
    }
    auto* const process = system.ApplicationProcess();
    if (!finished || !process) {
        std::fprintf(stderr, "clock_exit=FAIL callback=%d process=%d\n", finished, process != nullptr);
        return 5;
    }
    const Common::ProcessAddress output{GetInteger(process->GetEntryPoint()) + 0x2000};
    const auto actual = process->GetMemory().Read64(output);
    if (vulkan && !CompositeClock(system, *process, window, check_frame)) {
        return 13;
    }
    const auto expected = nx2 ? Common::WallClock::Switch2CNTFRQ : Common::WallClock::CNTFRQ;
    const auto layout = nx2 ? Settings::MemoryLayout::Memory_12Gb : Settings::MemoryLayout::Memory_4Gb;
    const auto backing = system.DeviceMemory().buffer.BackingSize();
    using Kernel::Board::Nintendo::Nx::KSystemControl;
    const bool correct = actual == expected && Settings::CurrentProgramIsSwitch2() == nx2 &&
                         Settings::values.memory_layout_mode.GetValue() == layout &&
                         backing == KSystemControl::Init::GetIntendedMemorySize() &&
                         (!nx2 || process->GetProgramId() == ClockGuest::ProgramId);
    std::printf("clock_backing_bytes=%zu\n", backing);
    std::printf("clock_boot=%s renderer=%s nx2=%d frequency=%llu\n", correct ? "PASS" : "FAIL",
                vulkan ? "vulkan" : "null", Settings::CurrentProgramIsSwitch2(),
                static_cast<unsigned long long>(actual));
    return correct ? 0 : 6;
}

}

int BootClock(const std::filesystem::path& directory, bool nx2, const ClockHost* host,
               const std::function<bool()>& check_frame, uint32_t cpu) {
    const auto image = directory / (nx2 ? "main" : "Clock test.nro");
    if (!std::filesystem::is_empty(directory) || !ClockGuest::Write(image, nx2)) {
        return 2;
    }
    return RunProgram({image, nx2}, host, 15, true, check_frame, nullptr, cpu);
}

int RunHomebrew(const Homebrew& program, unsigned max_seconds, const ClockHost* host, uint32_t cpu) {
    if (!max_seconds || max_seconds > 300 || (host && !host->window)) {
        return 1;
    }
    return RunProgram(program, host, max_seconds, false, {}, nullptr, cpu);
}

int RunGame(const Homebrew& program, const ClockHost& host, const GameSession& session) {
    return RunProgram(program, &host, 24 * 60 * 60, false, {}, &session);
}

}
