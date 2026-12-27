// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <filesystem>
#include <functional>
#include "core_api.h"

namespace Eglantine {

struct Homebrew;

int BootClock(const std::filesystem::path& directory, bool nx2, const ClockHost* host = nullptr,
              const std::function<bool()>& check_frame = {}, uint32_t cpu = 0);
int RunHomebrew(const Homebrew& program, unsigned max_seconds, const ClockHost* host, uint32_t cpu = 0);
int RunGame(const Homebrew& program, const ClockHost& host, const GameSession& session);

}
