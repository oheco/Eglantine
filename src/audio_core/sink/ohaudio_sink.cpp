// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

#include "audio_core/sink/ohaudio_renderer.h"
#include "audio_core/sink/ohaudio_sink.h"
#include "common/logging.h"
#include "common/polyfill_thread.h"

namespace AudioCore::Sink {
namespace {

class OHAudioSinkStream final : public SinkStream {
public:
    OHAudioSinkStream(Core::System& system_, StreamType type_, u32 channels,
                      const std::string& name_)
        : SinkStream{system_, type_} {
        system_channels = channels;
        device_channels = type == StreamType::In ? channels : OHAudioRenderer::Channels;
        name = name_;
    }

    ~OHAudioSinkStream() override {
        Finalize();
    }

    void Start(bool = false) override {
        std::scoped_lock lock{backend_mutex};
        if (finalized || !paused) {
            return;
        }
        paused = false;
        if (type == StreamType::In) {
            StartSilentDevice();
            return;
        }

        callback_frames = 0;
        auto result = renderer.Get() ? AUDIOSTREAM_SUCCESS
                                     : renderer.Open(TargetSampleRate, TargetSampleCount);
        if (result == AUDIOSTREAM_SUCCESS) {
            result = OH_AudioRenderer_Start(renderer.Get());
        }
        if (result != AUDIOSTREAM_SUCCESS) {
            LOG_WARNING(Audio_Sink, "OHAudio failed to start ({}); using silence",
                        static_cast<int>(result));
            renderer.Close();
            StartSilentDevice();
            return;
        }
        monitor = std::jthread([this](std::stop_token stop) {
            u64 previous{};
            while (Common::StoppableTimedWait(stop, std::chrono::seconds{1})) {
                const u64 current = GetCallbackFrames();
                if (previous == current) {
                    LOG_WARNING(Audio_Sink,
                                "OHAudio callbacks stalled; using silence until restart");
                    OH_AudioRenderer_Stop(renderer.Get());
                    renderer.Close();
                    StartSilentDevice();
                    break;
                }
                previous = current;
            }
        });
    }

    void Stop() override {
        std::scoped_lock lock{backend_mutex};
        StopLocked();
    }

    void Finalize() override {
        std::scoped_lock lock{backend_mutex};
        finalized = true;
        StopLocked();
        renderer.Close();
    }

    u64 GetCallbackFrames() const {
        return callback_frames.load(std::memory_order_relaxed);
    }

private:
    void StopLocked() {
        if (paused) {
            return;
        }
        SignalPause();
        if (monitor.joinable()) {
            monitor.request_stop();
            monitor.join();
        }
        StopSilentDevice();
        if (renderer.Get() && OH_AudioRenderer_Stop(renderer.Get()) != AUDIOSTREAM_SUCCESS) {
            renderer.Close();
        }
    }

    static void Write(void* user, std::span<s16> samples, std::size_t frames) {
        auto& self = *static_cast<OHAudioSinkStream*>(user);
        self.callback_frames.fetch_add(frames, std::memory_order_relaxed);
        self.ProcessAudioOutAndRender(samples, frames);
    }

    std::mutex backend_mutex;
    bool finalized{};
    std::atomic<u64> callback_frames{};
    OHAudioRenderer renderer{Write, this};
    std::jthread monitor;
};

}

SinkStream* OHAudioSink::AcquireSinkStream(Core::System& system, u32 channels,
                                           const std::string& name, StreamType type) {
    std::scoped_lock lock{streams_mutex};
    system_channels = channels;
    auto& stream =
        streams.emplace_back(std::make_unique<OHAudioSinkStream>(system, type, channels, name));
    stream->SetDeviceVolume(device_volume);
    stream->SetSystemVolume(system_volume);
    return stream.get();
}

void OHAudioSink::CloseStream(SinkStream* stream) {
    std::scoped_lock lock{streams_mutex};
    std::erase_if(streams, [stream](const auto& entry) { return entry.get() == stream; });
}

void OHAudioSink::CloseStreams() {
    std::scoped_lock lock{streams_mutex};
    streams.clear();
}

u64 OHAudioSink::GetCallbackFrames(const SinkStream* stream) const {
    std::scoped_lock lock{streams_mutex};
    for (const auto& entry : streams) {
        if (entry.get() == stream) {
            return static_cast<const OHAudioSinkStream&>(*entry).GetCallbackFrames();
        }
    }
    return 0;
}

f32 OHAudioSink::GetDeviceVolume() const {
    std::scoped_lock lock{streams_mutex};
    return device_volume;
}

void OHAudioSink::SetDeviceVolume(f32 volume) {
    std::scoped_lock lock{streams_mutex};
    device_volume = volume;
    for (auto& stream : streams) {
        stream->SetDeviceVolume(volume);
    }
}

void OHAudioSink::SetSystemVolume(f32 volume) {
    std::scoped_lock lock{streams_mutex};
    system_volume = volume;
    for (auto& stream : streams) {
        stream->SetSystemVolume(volume);
    }
}

}
