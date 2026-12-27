// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include_next <stdatomic.h>
#undef atomic_load_explicit
#define atomic_load_explicit(ptr, order)                 \
    ({                                                   \
        __typeof__(*(ptr)) value;                        \
        __atomic_load((ptr), &value, (order));           \
        value;                                           \
    })
