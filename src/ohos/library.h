// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "ohos/homebrew.h"

namespace Eglantine {

std::string LibraryRequest(const std::filesystem::path& files, std::string_view action,
                           std::string_view id, const std::vector<std::string>& names,
                           const std::vector<int>& descriptors);
std::optional<Homebrew> OpenGame(const std::filesystem::path& files, std::string_view id,
                                 const std::function<bool()>& cancelled = {});

}
