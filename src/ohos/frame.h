// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <native_image/native_image.h>

namespace Eglantine {

bool ConsumeFrame(OH_NativeImage* image, bool check_clock, bool capture);

}
