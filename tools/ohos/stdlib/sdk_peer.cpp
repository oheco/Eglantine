// SPDX-License-Identifier: GPL-3.0-or-later

#include <stdexcept>
#include <string>
#include <type_traits>
#include <vector>

static_assert(_LIBCPP_VERSION == 15004);
static_assert(std::is_same_v<std::string, std::__n1::string>);

std::string UpdateFromSdk(std::vector<std::string>& values) {
    values.emplace_back(64, 'b');
    return values.front() + values.back();
}

void ThrowFromSdk(const std::string& value) {
    throw std::runtime_error(value);
}
