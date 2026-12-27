// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <catch2/catch_test_macros.hpp>
#include "common/host_memory.h"
#include "core/hle/kernel/board/nintendo/nx/k_system_control.h"

TEST_CASE("OHOS NX2 sparse backing preserves high physical offsets", "[ohos][host_memory][nx2]") {
    constexpr size_t Granule = 65536;
    constexpr size_t GiB = size_t{1} << 30;
    constexpr size_t Backing =
        12 * GiB + Kernel::Board::Nintendo::Nx::KSystemControl::Nx2GraphicsServerMemorySize;
    constexpr size_t GuestSize = size_t{1} << 39;
    constexpr std::array offsets{size_t{0}, 4 * GiB, 8 * GiB, 12 * GiB, Backing - Granule};
    Common::HostMemory memory{Backing, GuestSize};
    REQUIRE(memory.BackingSize() == Backing);
    REQUIRE(memory.VirtualSize() == GuestSize);
    const auto* data = memory.BackingBasePointer();
    REQUIRE(data != nullptr);
    for (size_t i = 0; i < offsets.size(); ++i) {
        memory.ClearBackingRegion(offsets[i], Granule, static_cast<u8>(i + 1));
    }
    for (size_t i = 0; i < offsets.size(); ++i) {
        CHECK(data[offsets[i]] == i + 1);
        CHECK(data[offsets[i] + Granule - 1] == i + 1);
    }
    memory.ClearBackingRegion(8 * GiB, Granule, 0);
    REQUIRE(memory.IsBackingHole(8 * GiB, Granule));
    CHECK(data[0] == 1);
    CHECK(data[4 * GiB] == 2);
    CHECK(data[8 * GiB] == 0);
    CHECK(data[12 * GiB] == 4);
    CHECK(data[Backing - 1] == 5);
}

TEST_CASE("OHOS page-table fallback retains reclaimable backing", "[ohos][host_memory]") {
    constexpr size_t Granule = 65536;
    constexpr size_t Unreservable = size_t{1} << 62;
    Common::HostMemory memory{2 * Granule, Unreservable};
    REQUIRE(memory.VirtualBasePointer() == nullptr);
    REQUIRE_FALSE(memory.IsInVirtualRange(nullptr));
    REQUIRE_FALSE(memory.IsInVirtualRange(memory.BackingBasePointer()));
    memory.ClearBackingRegion(0, 2 * Granule, 0x5a);
    REQUIRE_FALSE(memory.IsBackingHole(0, Granule));
    memory.ClearBackingRegion(0, Granule, 0);
    CHECK(memory.IsBackingHole(0, Granule));
    CHECK(memory.BackingBasePointer()[0] == 0);
    CHECK(memory.BackingBasePointer()[Granule] == 0x5a);
}

TEST_CASE("OHOS fastmem maps both ends of a 38-bit arena", "[ohos][host_memory]") {
    constexpr size_t Page = 4096;
    constexpr size_t GuestSize = size_t{1} << 38;
    constexpr size_t Last = GuestSize - Page;
    constexpr auto Access = Common::MemoryPermission::ReadWrite;
    Common::HostMemory memory{2 * Page, GuestSize};
    volatile auto* guest = memory.VirtualBasePointer();
    volatile auto* backing = memory.BackingBasePointer();
    REQUIRE(guest != nullptr);
    REQUIRE(backing != nullptr);
    memory.Map(0, Page, Page, Access, false);
    memory.Map(Last, Page, Page, Access, false);
    guest[GuestSize - 1] = 0xa5;
    CHECK(backing[2 * Page - 1] == 0xa5);
    CHECK(guest[Page - 1] == 0xa5);
    memory.Unmap(Last, Page, false);
    memory.Map(Last, 0, Page, Access, false);
    guest[GuestSize - 1] = 0x5a;
    CHECK(backing[Page - 1] == 0x5a);
    CHECK(guest[Page - 1] == 0xa5);
    memory.Unmap(Last, Page, false);
    memory.Unmap(0, Page, false);
}
