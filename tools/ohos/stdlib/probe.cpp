// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <format>
#include <mutex>
#include <ranges>
#include <source_location>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#if !defined(__aarch64__) || !defined(__OHOS__)
#error Expected a native OHOS ARM64 target
#endif

static_assert(_LIBCPP_VERSION == 200100);
static_assert(_LIBCPP_ABI_VERSION == 1);
static_assert(std::is_same_v<std::string, std::__n1::string>);

std::string UpdateFromSdk(std::vector<std::string>& values);
void ThrowFromSdk(const std::string& value);

namespace {

thread_local int local_value{};

bool CheckThreads() {
    alignas(std::atomic_ref<int>::required_alignment) int counter{};
    std::atomic_ref<int> progress{counter};
    std::atomic<bool> ready{};
    std::mutex mutex;
    std::condition_variable_any cv;
    local_value = 7;
    std::jthread worker([&](std::stop_token token) {
        std::unique_lock lock{mutex};
        ready.store(true);
        ready.notify_one();
        cv.wait(lock, token, [] { return false; });
        if (token.stop_requested() && local_value == 0) {
            progress.fetch_add(2);
        }
    });
    ready.wait(false);
    std::stop_callback callback(worker.get_stop_token(), [&] { progress.fetch_add(1); });
    const bool stopped = worker.request_stop();
    worker.join();
    return stopped && progress.load() == 3 && local_value == 7;
}

bool CheckSdkAbi() {
    std::vector<std::string> values{std::string(48, 'a')};
    const auto combined = UpdateFromSdk(values);
    if (values.size() != 2 || combined != std::string(48, 'a') + std::string(64, 'b')) {
        return false;
    }
    try {
        ThrowFromSdk(combined);
        return false;
    } catch (const std::runtime_error& error) {
        if (combined != error.what()) {
            return false;
        }
    }
    try {
        std::rethrow_exception(std::make_exception_ptr(std::runtime_error(combined)));
    } catch (const std::runtime_error& error) {
        return combined == error.what();
    }
}

bool CheckLibrary(const std::source_location location = std::source_location::current()) {
    constexpr std::array values{1, 2, 3, 4};
    const auto projected = values | std::views::transform([](int value) { return value * 2; });
    return location.line() && std::filesystem::path(location.file_name()).filename() == "probe.cpp" &&
           std::ranges::equal(projected, std::array{2, 4, 6, 8}) && std::format("{}", 20) == "20";
}

}

extern "C" __attribute__((visibility("default"))) int CheckLibcpp() {
    const bool threads = CheckThreads();
    const bool abi = CheckSdkAbi();
    const bool library = CheckLibrary();
    std::printf("libc++=%d ABI=std::__n1 jthread/stop_token/atomic_ref/TLS=%d "
                "SDK containers/exceptions=%d ranges/source_location/format/filesystem=%d\n",
                _LIBCPP_VERSION, threads, abi, library);
    return threads && abi && library ? 0 : 1;
}
