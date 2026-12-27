// SPDX-License-Identifier: GPL-3.0-or-later

#include <memory>
#include <utility>

#include <ohaudio/native_audiostreambuilder.h>

#include "audio_core/sink/ohaudio_renderer.h"

namespace AudioCore::Sink {

OHAudioRenderer::~OHAudioRenderer() {
    Close();
}

OH_AudioStream_Result OHAudioRenderer::Open(int32_t sample_rate, int32_t callback_frames) {
    if (renderer) {
        return AUDIOSTREAM_ERROR_ILLEGAL_STATE;
    }
    if (!write || sample_rate <= 0 || callback_frames <= 0) {
        return AUDIOSTREAM_ERROR_INVALID_PARAM;
    }

    OH_AudioStreamBuilder* builder{};
    auto result = OH_AudioStreamBuilder_Create(&builder, AUDIOSTREAM_TYPE_RENDERER);
    if (result != AUDIOSTREAM_SUCCESS) {
        return result;
    }
    const std::unique_ptr<OH_AudioStreamBuilder, decltype(&OH_AudioStreamBuilder_Destroy)> guard{
        builder, OH_AudioStreamBuilder_Destroy};
    if ((result = OH_AudioStreamBuilder_SetSamplingRate(builder, sample_rate)) !=
            AUDIOSTREAM_SUCCESS ||
        (result = OH_AudioStreamBuilder_SetChannelCount(builder, Channels)) !=
            AUDIOSTREAM_SUCCESS ||
        (result = OH_AudioStreamBuilder_SetSampleFormat(builder, AUDIOSTREAM_SAMPLE_S16LE)) !=
            AUDIOSTREAM_SUCCESS ||
        (result = OH_AudioStreamBuilder_SetEncodingType(builder, AUDIOSTREAM_ENCODING_TYPE_RAW)) !=
            AUDIOSTREAM_SUCCESS ||
        (result = OH_AudioStreamBuilder_SetRendererInfo(builder, AUDIOSTREAM_USAGE_GAME)) !=
            AUDIOSTREAM_SUCCESS ||
        (result = OH_AudioStreamBuilder_SetRendererWriteDataCallback(builder, WriteData, this)) !=
            AUDIOSTREAM_SUCCESS) {
        return result;
    }
    static_cast<void>(OH_AudioStreamBuilder_SetFrameSizeInCallback(builder, callback_frames));
    return OH_AudioStreamBuilder_GenerateRenderer(builder, &renderer);
}

OH_AudioStream_Result OHAudioRenderer::Close() {
    return renderer ? OH_AudioRenderer_Release(std::exchange(renderer, nullptr))
                    : AUDIOSTREAM_SUCCESS;
}

OH_AudioData_Callback_Result OHAudioRenderer::WriteData(OH_AudioRenderer*, void* context,
                                                        void* data, int32_t bytes) {
    constexpr int32_t FrameSize = Channels * sizeof(int16_t);
    if (!context || !data || bytes <= 0 || bytes % FrameSize != 0 ||
        reinterpret_cast<uintptr_t>(data) % alignof(int16_t) != 0) {
        return AUDIO_DATA_CALLBACK_RESULT_INVALID;
    }
    auto& self = *static_cast<OHAudioRenderer*>(context);
    const auto frames = static_cast<std::size_t>(bytes / FrameSize);
    self.write(self.user, {static_cast<int16_t*>(data), frames * Channels}, frames);
    return AUDIO_DATA_CALLBACK_RESULT_VALID;
}

}
