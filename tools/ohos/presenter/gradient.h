// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <cstdint>

namespace Eglantine {

using Gradient = std::array<std::uint32_t, 12>;
bool ComputeGuestGradient(Gradient& output);

}
