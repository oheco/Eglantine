// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <chrono>
#include <catch2/catch_test_macros.hpp>

#include "ohos/frame_pacer.h"
#include "video_core/renderer_vulkan/vk_present_manager.h"

TEST_CASE("OHOS only overlaps acquisition on a stable split render queue", "[ohos_sync]") {
    using Vulkan::PlanPresentWait;
    using Vulkan::PresentWorkerWait;
    for (const bool split : {false, true}) {
        for (const bool recreate : {false, true}) {
            CHECK(PlanPresentWait(true, true, recreate, split) == PresentWorkerWait::None);
            CHECK(PlanPresentWait(true, false, recreate, split) == PresentWorkerWait::None);
            CHECK(PlanPresentWait(false, false, recreate, split) == PresentWorkerWait::None);
        }
        CHECK(PlanPresentWait(false, true, true, split) == PresentWorkerWait::BeforeAcquire);
    }
    CHECK(PlanPresentWait(false, true, false, false) == PresentWorkerWait::BeforeAcquire);
    CHECK(PlanPresentWait(false, true, false, true) == PresentWorkerWait::AfterAcquire);
}

TEST_CASE("OHOS capture rotates independently owned slots and reads the last draw", "[ohos_sync]") {
    for (const bool split : {false, true}) {
        Vulkan::AppletCaptureSlots slots;
        std::array<unsigned, 2> draws{};
        const unsigned depth = split ? 2 : 1;
        CHECK(draws[slots.Current()] == 0);
        for (unsigned frame = 1; frame <= 24; ++frame) {
            const auto next = slots.Next(frame == 1 ? split : !split);
            REQUIRE(next < depth);
            REQUIRE(slots.Count() == depth);
            CHECK(draws[next] == (frame > depth ? frame - depth : 0));
            draws[next] = frame;
            CHECK(draws[slots.Current()] == frame);
        }
    }
}

TEST_CASE("OHOS presentation limits follow absolute time without fractional drift", "[ohos_sync]") {
    using namespace std::chrono_literals;
    using Clock = Eglantine::FrameSchedule::Clock;
    const Clock::time_point start{1s};
    Eglantine::FrameSchedule off{0};
    CHECK(off.Next(start) == start);
    CHECK(off.Next(start + 37ms) == start + 37ms);
    for (const unsigned fps : {30u, 60u}) {
        Eglantine::FrameSchedule schedule{fps};
        auto now = start;
        for (unsigned frame = 1; frame <= fps * 2; ++frame) {
            const auto deadline = schedule.Next(now);
            CHECK(deadline == start + 1'000'000'000ns * frame / fps);
            CHECK(deadline - now <= 1'000'000'000ns / fps + 1ns);
            now = deadline + (frame % 7) * 1ms;
        }
    }
}

TEST_CASE("OHOS presentation drops stale deadlines on stalls and pause", "[ohos_sync]") {
    using namespace std::chrono_literals;
    using Clock = Eglantine::FrameSchedule::Clock;
    const Clock::time_point start{1s};
    for (const unsigned fps : {30u, 60u}) {
        Eglantine::FrameSchedule schedule{fps};
        const auto period = 1'000'000'000ns / fps;
        CHECK(schedule.Next(start) == start + period);
        CHECK(schedule.Next(start + 2s) == start + 2s);
        CHECK(schedule.Next(start + 2s + 1ms) == start + 2s + period);
        schedule.Reset();
        const auto resume = start + 3s;
        CHECK(schedule.Next(resume) == resume + period);
    }
}
