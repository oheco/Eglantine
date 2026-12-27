// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <optional>
#include <span>
#include <vector>

#include "common/common_types.h"
#include "video_core/nvn/shader/nvn_descriptor_layout.h"

namespace Vulkan::Nvn {

struct DiscardStore {
    std::vector<u32> fragment;
    bool per_instance{};
};

[[nodiscard]] std::optional<DiscardStore> TranslateDiscardStore(
    std::span<const u32> vertex, const VideoCommon::Nvn::DescriptorLayout& descriptors);

}
