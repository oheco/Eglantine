// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>

namespace Eglantine {

class FrameSchedule {
public:
    using Clock = std::chrono::steady_clock;

    explicit FrameSchedule(unsigned fps) : rate{fps} {}

    void Reset() {
        deadline.reset();
        remainder = 0;
    }

    [[nodiscard]] Clock::time_point Next(Clock::time_point now) {
        if (rate == 0) {
            return now;
        }
        const auto numerator = 1'000'000'000u + remainder;
        const auto period = std::chrono::nanoseconds{numerator / rate};
        remainder = numerator % rate;
        const auto next = deadline.value_or(now) + period;
        if (next <= now) {
            deadline = now;
            remainder = 0;
        } else {
            deadline = std::min(next, now + period);
        }
        return *deadline;
    }

    const unsigned rate;

private:
    std::optional<Clock::time_point> deadline;
    unsigned remainder{};
};

class FramePacer {
public:
    explicit FramePacer(unsigned fps) : schedule{fps} {}

    void AfterPresent() {
        if (schedule.rate == 0) {
            return;
        }
        std::unique_lock lock{mutex};
        if (paused) {
            return;
        }
        const auto now = FrameSchedule::Clock::now();
        const auto deadline = schedule.Next(now);
        if (deadline > now) {
            changed.wait_until(lock, deadline, [this, epoch = generation] { return generation != epoch; });
        }
    }

    void SetPaused(bool pause) {
        if (schedule.rate == 0) {
            return;
        }
        {
            std::scoped_lock lock{mutex};
            paused = pause;
            ++generation;
            schedule.Reset();
        }
        changed.notify_all();
    }

private:
    FrameSchedule schedule;
    std::mutex mutex;
    std::condition_variable changed;
    unsigned generation{};
    bool paused{};
};

}
