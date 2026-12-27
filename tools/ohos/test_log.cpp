// SPDX-License-Identifier: GPL-3.0-or-later

#include <cstdio>
#include <cstdlib>
#include "common/assert.h"
#include "common/logging.h"

namespace Common::Log {

bool IsLevelEnabled(Class, Level level) {
    return level >= Level::Info;
}

void FmtLogMessageImpl(Class category, Level level, const char* file, unsigned int line,
                       const char* function, fmt::string_view message, const fmt::format_args& args) {
    if (IsLevelEnabled(category, level)) {
        fmt::print(stderr, "{}:{} {}: {}\n", file, line, function, fmt::vformat(message, args));
    }
}

}

void AssertFailSoftImpl() {
    std::abort();
}

void AssertFatalImpl() {
    std::abort();
}
