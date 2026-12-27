// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <mutex>
#include <vector>

#include "audio_core/sink/sink.h"

namespace AudioCore::Sink {

class OHAudioSink final : public Sink {
public:
    SinkStream* AcquireSinkStream(Core::System& system, u32 system_channels,
                                  const std::string& name, StreamType type) override;
    void CloseStream(SinkStream* stream) override;
    void CloseStreams() override;
    f32 GetDeviceVolume() const override;
    void SetDeviceVolume(f32 volume) override;
    void SetSystemVolume(f32 volume) override;
    u64 GetCallbackFrames(const SinkStream* stream) const;

private:
    mutable std::mutex streams_mutex;
    std::vector<SinkStreamPtr> streams;
    f32 system_volume{1.0f};
};

}
