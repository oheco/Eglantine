// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

#include <ohaudio/native_audiorenderer.h>

namespace AudioCore::Sink {

class OHAudioRenderer final {
public:
    static constexpr int32_t Channels = 2;
    using WriteFn = void (*)(void*, std::span<int16_t>, std::size_t);

    OHAudioRenderer(WriteFn write_, void* user_) : write{write_}, user{user_} {}
    ~OHAudioRenderer();
    OHAudioRenderer(const OHAudioRenderer&) = delete;
    OHAudioRenderer& operator=(const OHAudioRenderer&) = delete;

    OH_AudioStream_Result Open(int32_t sample_rate, int32_t callback_frames);
    OH_AudioStream_Result Close();

    OH_AudioRenderer* Get() const {
        return renderer;
    }

private:
    static OH_AudioData_Callback_Result WriteData(OH_AudioRenderer*, void* context, void* data,
                                                  int32_t bytes);

    const WriteFn write;
    void* const user;
    OH_AudioRenderer* renderer{};
};

}
