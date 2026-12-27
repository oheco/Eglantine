// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <thread>

#include "audio_core/sink/ohaudio_renderer.h"
#include "common/settings_enums.h"

#if !defined(__aarch64__) || !defined(__OHOS__)
#error Expected a native ARM64 HarmonyOS build
#endif

namespace {
using namespace std::chrono_literals;
using AudioCore::Sink::OHAudioRenderer;
using Settings::AudioEngine;

static_assert(static_cast<u32>(AudioEngine::Auto) == 0);
static_assert(static_cast<u32>(AudioEngine::Cubeb) == 1);
static_assert(static_cast<u32>(AudioEngine::Sdl3) == 2);
static_assert(static_cast<u32>(AudioEngine::Null) == 3);
static_assert(static_cast<u32>(AudioEngine::OHAudio) == 4);

struct Counts {
    std::atomic<unsigned> callbacks{};
    std::atomic<std::size_t> frames{};
    std::atomic<bool> malformed{};
};

void Silence(void* user, std::span<int16_t> samples, std::size_t frames) {
    auto& counts = *static_cast<Counts*>(user);
    std::fill(samples.begin(), samples.end(), int16_t{});
    if (frames == 0 || samples.size() != frames * 2) {
        counts.malformed = true;
    }
    counts.frames += frames;
    ++counts.callbacks;
}

bool Check(OH_AudioStream_Result result, const char* operation) {
    if (result != AUDIOSTREAM_SUCCESS) {
        std::fprintf(stderr, "%s failed: %d\n", operation, static_cast<int>(result));
        return false;
    }
    return true;
}

bool PlaySilence(OH_AudioRenderer* renderer, const Counts& counts) {
    bool silent{};
    if (!Check(OH_AudioRenderer_GetSilentModeAndMixWithOthers(renderer, &silent), "read silence") ||
        !silent) {
        std::fprintf(stderr, "Silent mixing is not enabled; refusing to start\n");
        return false;
    }
    const auto before = counts.callbacks.load();
    const auto first_frame = counts.frames.load();
    if (!Check(OH_AudioRenderer_Start(renderer), "start")) {
        return false;
    }
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (counts.callbacks.load() < before + 4 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(5ms);
    }
    OH_AudioStream_State state{};
    if (!Check(OH_AudioRenderer_Stop(renderer), "stop") ||
        !Check(OH_AudioRenderer_GetCurrentState(renderer, &state), "read stopped state") ||
        state != AUDIOSTREAM_STATE_STOPPED) {
        return false;
    }
    const auto stopped = counts.callbacks.load();
    const auto frames = counts.frames.load() - first_frame;
    std::this_thread::sleep_for(60ms);
    std::printf("silent_mix=true callbacks=%u frames=%zu stopped=true late_callbacks=%u\n",
                stopped - before, frames, counts.callbacks.load() - stopped);
    return stopped >= before + 4 && frames > 0 && !counts.malformed && counts.callbacks == stopped;
}

}

int main() {
    if (Settings::CanonicalizeEnum(AudioEngine::OHAudio) != "ohaudio" ||
        Settings::ToEnum<AudioEngine>("ohaudio") != AudioEngine::OHAudio ||
        Settings::EnumMetadata<AudioEngine>::GetLast() != AudioEngine::OHAudio) {
        return 1;
    }
    Counts counts;
    OHAudioRenderer output{Silence, &counts};
    if (output.Open(0, 240) != AUDIOSTREAM_ERROR_INVALID_PARAM || output.Get() ||
        !Check(output.Open(48'000, 240), "open") || !output.Get() ||
        output.Open(48'000, 240) != AUDIOSTREAM_ERROR_ILLEGAL_STATE) {
        return 2;
    }
    auto* renderer = output.Get();
    int32_t rate{};
    int32_t channels{};
    int32_t callback_frames{};
    OH_AudioStream_SampleFormat format{};
    OH_AudioStream_EncodingType encoding{};
    if (!Check(OH_AudioRenderer_SetSilentModeAndMixWithOthers(renderer, true), "set silence") ||
        !Check(OH_AudioRenderer_GetSamplingRate(renderer, &rate), "sample rate") ||
        !Check(OH_AudioRenderer_GetChannelCount(renderer, &channels), "channels") ||
        !Check(OH_AudioRenderer_GetFrameSizeInCallback(renderer, &callback_frames), "frame size") ||
        !Check(OH_AudioRenderer_GetSampleFormat(renderer, &format), "format") ||
        !Check(OH_AudioRenderer_GetEncodingType(renderer, &encoding), "encoding") ||
        rate != 48'000 || channels != 2 || format != AUDIOSTREAM_SAMPLE_S16LE ||
        encoding != AUDIOSTREAM_ENCODING_TYPE_RAW) {
        return 3;
    }
    std::printf("OHAudio rate=%d channels=%d format=S16LE encoding=PCM callback_frames=%d "
                "engine=ohaudio:4\n",
                rate, channels, callback_frames);
    if (!PlaySilence(renderer, counts) || !PlaySilence(renderer, counts)) {
        return 4;
    }
    const auto callbacks = counts.callbacks.load();
    if (!Check(output.Close(), "release") || output.Get() ||
        !Check(output.Close(), "close again")) {
        return 5;
    }
    std::this_thread::sleep_for(60ms);
    if (counts.callbacks != callbacks) {
        return 6;
    }
    std::puts("PASS restart, release, double-close and callback quiescence");
    return 0;
}
