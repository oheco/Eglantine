#include <array>
#include <cstdio>
#include <span>

consteval int Sum(std::span<const int> values) {
    int total{};
    for (const int value : values) {
        total += value;
    }
    return total;
}

int main() {
    constexpr std::array values{10, 12, 20};
    static_assert(Sum(values) == 42);
    std::printf("Native C++20 smoke test: %d\n", Sum(values));
}
