// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <catch2/catch_test_macros.hpp>

#include <cerrno>
#include <cstring>

#include "common/host_memory.h"
#include "common/literals.h"
#include "common/scope_exit.h"

#ifdef _WIN32
#include <windows.h>
#elif defined(__linux__)
#include <fcntl.h>
#include <sys/uio.h>
#include <unistd.h>
#endif

using Common::HostMemory;
using namespace Common::Literals;

#if defined(__OHOS__)
static constexpr size_t VIRTUAL_SIZE = 1ULL << 38;
#else
static constexpr size_t VIRTUAL_SIZE = 1ULL << 39;
#endif
static constexpr size_t BACKING_SIZE = 4_GiB;
static constexpr auto PERMS = Common::MemoryPermission::ReadWrite;
static constexpr auto HEAP = false;

#if defined(__OHOS__)
TEST_CASE("HostMemory: OHOS guarded data window and aliases", "[common][host_memory]") {
    constexpr size_t Size = 14_GiB;
    constexpr size_t Page = 4_KiB;
    constexpr size_t Last = VIRTUAL_SIZE - Page;
    HostMemory mem(Size, VIRTUAL_SIZE);
    u8* const base = mem.VirtualBasePointer();
    REQUIRE(base != nullptr);
    const auto address = reinterpret_cast<uintptr_t>(base);
    CHECK(address % 2_MiB == 0);
    CHECK(address + VIRTUAL_SIZE < 512_GiB);
    CHECK_FALSE(mem.MappingFailed());
    CHECK(mem.VirtualSize() == VIRTUAL_SIZE);

    const auto access = [](uintptr_t where, bool read, bool write) {
        u8 value = 17;
        iovec local{&value, 1};
        iovec remote{reinterpret_cast<void*>(where), 1};
        const auto read_result = process_vm_readv(getpid(), &local, 1, &remote, 1, 0);
        const int read_error = errno;
        const auto write_result = process_vm_writev(getpid(), &local, 1, &remote, 1, 0);
        const int write_error = errno;
        CHECK(read_result == (read ? 1 : -1));
        CHECK(write_result == (write ? 1 : -1));
        if (!read) {
            CHECK(read_error == EFAULT);
        }
        if (!write) {
            CHECK(write_error == EFAULT);
        }
    };
    access(address - Page, false, false);
    access(address, false, false);
    access(address + Last, false, false);
    access(address + VIRTUAL_SIZE, false, false);
    mem.Map(0, Size - Page, Page, PERMS, HEAP);
    mem.Map(Last, Size - Page, Page, PERMS, HEAP);
    access(address, true, true);
    access(address + Last, true, true);
    volatile u8* const alias = base;
    alias[VIRTUAL_SIZE - 1] = 51;
    CHECK(alias[Page - 1] == 51);
    CHECK(mem.BackingBasePointer()[Size - 1] == 51);
    mem.Protect(0, VIRTUAL_SIZE, Common::MemoryPermission::Read);
    access(address, true, false);
    access(address + Last, true, false);
    access(address + Page, false, false);
    mem.Unmap(0, Page, HEAP);
    mem.Protect(0, VIRTUAL_SIZE, PERMS);
    access(address, false, false);
    access(address + Last, true, true);
    mem.Unmap(Last, 2 * Page, HEAP);
    access(address + Last, false, false);
    mem.Map(Last, 0, 2 * Page, PERMS, HEAP);
    access(address + Last, true, true);
    mem.Map(VIRTUAL_SIZE, 0, Page, PERMS, HEAP);
    CHECK_FALSE(mem.MappingFailed());
    mem.Map(SIZE_MAX - Page + 1, 0, 2 * Page, PERMS, HEAP);
    mem.Map(0, SIZE_MAX - Page + 1, 2 * Page, PERMS, HEAP);
    mem.Map(0, Size, Page, PERMS, HEAP);
    mem.Map(1, 0, Page, PERMS, HEAP);
    mem.Protect(VIRTUAL_SIZE, Page, PERMS);
    CHECK(mem.MappingFailed());
    access(address - Page, false, false);
    access(address, false, false);
    access(address + VIRTUAL_SIZE, false, false);
    mem.Unmap(0, VIRTUAL_SIZE, HEAP);
    access(address + Last, false, false);
}

TEST_CASE("HostMemory: OHOS absolute code views are isolated and reversible",
          "[common][host_memory]") {
    constexpr size_t Page = 4_KiB;
    constexpr auto RX = Common::MemoryPermission::Read | Common::MemoryPermission::Execute;
    HostMemory mem(14_GiB, VIRTUAL_SIZE);
    REQUIRE(mem.VirtualBasePointer() != nullptr);
    if (!mem.SupportsDirectExecution()) {
        SKIP("Anonymous executable pages or direct address range unavailable");
    }
    mem.EnableDirectMappedAddress();
    mem.EnableDirectMappedAddress();
    const auto base = reinterpret_cast<uintptr_t>(mem.VirtualBasePointer());
    REQUIRE(mem.VirtualSize() == base + VIRTUAL_SIZE);
    const auto first = base + 2_GiB;
    const auto second = first + Page;
    const auto last = mem.VirtualSize() - Page;
    constexpr size_t High = 14_GiB - Page;
    auto* const backing = mem.BackingBasePointer();
    const auto emit = [](u8* address, u32 immediate) {
        const u32 code[]{0x11000000U | (immediate << 10), 0xd65f03c0U};
        std::memcpy(address, code, sizeof(code));
    };
    const auto add = [](uintptr_t where) { return reinterpret_cast<int (*)(int)>(where)(5); };
    emit(backing + High, 37);
    emit(backing, 94);
    mem.Map(first, High, Page, {}, HEAP);
    mem.Map(second, 0, Page, PERMS, HEAP);
    mem.Map(last, High, Page, PERMS, HEAP);
    mem.Protect(first, Page * 2, RX);
    REQUIRE_FALSE(mem.MappingFailed());
    CHECK(add(first) == 42);
    CHECK(add(second) == 99);
    u8 value{};
    iovec local{&value, 1};
    iovec remote{reinterpret_cast<void*>(first), 1};
    REQUIRE(process_vm_writev(getpid(), &local, 1, &remote, 1, 0) == -1);
    mem.Map(first - Page, Page, Page, PERMS, HEAP);
    mem.Map(second + Page, Page * 2, Page, PERMS, HEAP);
    mem.ProtectDataOnly(first - 2 * Page, Page * 6, {});
    REQUIRE_FALSE(mem.MappingFailed());
    for (const auto where : {first - Page, second + Page}) {
        iovec data{reinterpret_cast<void*>(where), 1};
        CHECK(process_vm_readv(getpid(), &local, 1, &data, 1, 0) == -1);
    }
    CHECK(add(first) == 42);
    CHECK(add(second) == 99);
    mem.ProtectDataOnly(first - 2 * Page, Page * 6, PERMS);
    REQUIRE_FALSE(mem.MappingFailed());
    for (const auto where : {first - Page, second + Page}) {
        iovec data{reinterpret_cast<void*>(where), 1};
        CHECK(process_vm_writev(getpid(), &local, 1, &data, 1, 0) == 1);
    }
    REQUIRE(process_vm_writev(getpid(), &local, 1, &remote, 1, 0) == -1);
    iovec hole{reinterpret_cast<void*>(first - 2 * Page), 1};
    CHECK(process_vm_readv(getpid(), &local, 1, &hole, 1, 0) == -1);
    emit(reinterpret_cast<u8*>(last), 39);
    mem.Protect(first, Page, RX);
    CHECK(add(first) == 42);
    mem.Protect(first, Page, PERMS);
    REQUIRE_FALSE(mem.MappingFailed());
    CHECK(std::memcmp(reinterpret_cast<void*>(first), backing + High, 8) == 0);
    mem.Protect(first, Page * 2, RX);
    REQUIRE_FALSE(mem.MappingFailed());
    CHECK(add(first) == 44);
    CHECK(add(second) == 99);
    mem.Protect(first, Page * 2, PERMS);
    emit(reinterpret_cast<u8*>(second), 8);
    mem.Map(last, 0, Page, RX, HEAP);
    REQUIRE_FALSE(mem.MappingFailed());
    CHECK(add(last) == 13);
    mem.Unmap(0, mem.VirtualSize(), HEAP);
    REQUIRE_FALSE(mem.MappingFailed());
    CHECK(process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == -1);
    mem.Protect(first, Page, RX);
    CHECK(mem.MappingFailed());
}

TEST_CASE("HostMemory: OHOS direct mode rejects invalid code mappings", "[common][host_memory]") {
    constexpr size_t Page = 4_KiB;
    HostMemory mem(64_KiB, VIRTUAL_SIZE);
    if (!mem.SupportsDirectExecution()) {
        SKIP("Anonymous executable pages or direct address range unavailable");
    }
    mem.EnableDirectMappedAddress();
    const auto base = reinterpret_cast<uintptr_t>(mem.VirtualBasePointer());
    SECTION("below reservation") {
        mem.Map(base - Page, 0, Page, PERMS, HEAP);
    }
    SECTION("past end") {
        mem.Map(mem.VirtualSize() - Page, 0, 2 * Page, PERMS, HEAP);
    }
    SECTION("writable executable map") {
        mem.Map(base, 0, Page, PERMS | Common::MemoryPermission::Execute, HEAP);
    }
    SECTION("writable executable protection") {
        mem.Map(base, 0, Page, PERMS, HEAP);
        mem.Protect(base, Page, PERMS | Common::MemoryPermission::Execute);
    }
    SECTION("sparse text") {
        constexpr auto RX = Common::MemoryPermission::Read | Common::MemoryPermission::Execute;
        mem.Map(base, 0, 2 * Page, PERMS, HEAP);
        mem.Protect(base + Page, Page, RX);
        REQUIRE_FALSE(mem.MappingFailed());
        mem.Protect(base, 3 * Page, RX);
        u8 value = 5;
        iovec local{&value, 1};
        iovec remote{reinterpret_cast<void*>(base), 1};
        CHECK(process_vm_writev(getpid(), &local, 1, &remote, 1, 0) == 1);
    }
    CHECK(mem.MappingFailed());
    CHECK_FALSE(mem.SupportsDirectExecution());
}

TEST_CASE("HostMemory: OHOS full address space falls back to page tables", "[common][host_memory]") {
    HostMemory mem(64_KiB, 512_GiB);
    REQUIRE(mem.BackingBasePointer() != nullptr);
    CHECK(mem.VirtualBasePointer() == nullptr);
    CHECK_FALSE(mem.SupportsDirectExecution());
    mem.Map(0, 0, 4_KiB, PERMS, HEAP);
    mem.Protect(0, 4_KiB, PERMS);
    mem.Unmap(0, 4_KiB, HEAP);
    mem.BackingBasePointer()[0] = 31;
    CHECK(mem.BackingBasePointer()[0] == 31);
}
#endif

TEST_CASE("HostMemory: Initialize and deinitialize", "[common]") {
    {
        HostMemory mem(BACKING_SIZE, VIRTUAL_SIZE);
        REQUIRE(mem.BackingBasePointer() != nullptr);
    }
    {
        HostMemory mem(BACKING_SIZE, VIRTUAL_SIZE);
        REQUIRE(mem.BackingBasePointer() != nullptr);
    }
}

TEST_CASE("HostMemory: Simple map", "[common]") {
    HostMemory mem(BACKING_SIZE, VIRTUAL_SIZE);
    REQUIRE(mem.BackingBasePointer() != nullptr);
    mem.Map(0x5000, 0x8000, 0x1000, PERMS, HEAP);

    volatile u8* const data = mem.VirtualBasePointer() + 0x5000;
    data[0] = 50;
    REQUIRE(data[0] == 50);
}

TEST_CASE("HostMemory: Simple mirror map", "[common]") {
    HostMemory mem(BACKING_SIZE, VIRTUAL_SIZE);
    REQUIRE(mem.BackingBasePointer() != nullptr);
    mem.Map(0x5000, 0x3000, 0x2000, PERMS, HEAP);
    mem.Map(0x8000, 0x4000, 0x1000, PERMS, HEAP);

    volatile u8* const mirror_a = mem.VirtualBasePointer() + 0x5000;
    volatile u8* const mirror_b = mem.VirtualBasePointer() + 0x8000;
    mirror_b[0] = 76;
    REQUIRE(mirror_a[0x1000] == 76);
}

TEST_CASE("HostMemory: Simple unmap", "[common]") {
    HostMemory mem(BACKING_SIZE, VIRTUAL_SIZE);
    REQUIRE(mem.BackingBasePointer() != nullptr);
    mem.Map(0x5000, 0x3000, 0x2000, PERMS, HEAP);

    volatile u8* const data = mem.VirtualBasePointer() + 0x5000;
    data[75] = 50;
    REQUIRE(data[75] == 50);

    mem.Unmap(0x5000, 0x2000, HEAP);
}

TEST_CASE("HostMemory: Simple unmap and remap", "[common]") {
    HostMemory mem(BACKING_SIZE, VIRTUAL_SIZE);
    REQUIRE(mem.BackingBasePointer() != nullptr);
    mem.Map(0x5000, 0x3000, 0x2000, PERMS, HEAP);

    volatile u8* const data = mem.VirtualBasePointer() + 0x5000;
    data[0] = 50;
    REQUIRE(data[0] == 50);

    mem.Unmap(0x5000, 0x2000, HEAP);

    mem.Map(0x5000, 0x3000, 0x2000, PERMS, HEAP);
    REQUIRE(data[0] == 50);

    mem.Map(0x7000, 0x2000, 0x5000, PERMS, HEAP);
    REQUIRE(data[0x3000] == 50);
}

TEST_CASE("HostMemory: Nieche allocation", "[common]") {
    HostMemory mem(BACKING_SIZE, VIRTUAL_SIZE);
    REQUIRE(mem.BackingBasePointer() != nullptr);
    mem.Map(0x0000, 0, 0x20000, PERMS, HEAP);
    mem.Unmap(0x0000, 0x4000, HEAP);
    mem.Map(0x1000, 0, 0x2000, PERMS, HEAP);
    mem.Map(0x3000, 0, 0x1000, PERMS, HEAP);
    mem.Map(0, 0, 0x1000, PERMS, HEAP);
}

TEST_CASE("HostMemory: Full unmap", "[common]") {
    HostMemory mem(BACKING_SIZE, VIRTUAL_SIZE);
    REQUIRE(mem.BackingBasePointer() != nullptr);
    mem.Map(0x8000, 0, 0x4000, PERMS, HEAP);
    mem.Unmap(0x8000, 0x4000, HEAP);
    mem.Map(0x6000, 0, 0x16000, PERMS, HEAP);
}

TEST_CASE("HostMemory: Right out of bounds unmap", "[common]") {
    HostMemory mem(BACKING_SIZE, VIRTUAL_SIZE);
    REQUIRE(mem.BackingBasePointer() != nullptr);
    mem.Map(0x0000, 0, 0x4000, PERMS, HEAP);
    mem.Unmap(0x2000, 0x4000, HEAP);
    mem.Map(0x2000, 0x80000, 0x4000, PERMS, HEAP);
}

TEST_CASE("HostMemory: Left out of bounds unmap", "[common]") {
    HostMemory mem(BACKING_SIZE, VIRTUAL_SIZE);

    mem.Map(0x8000, 0, 0x4000, PERMS, HEAP);
    mem.Unmap(0x6000, 0x4000, HEAP);
    mem.Map(0x8000, 0, 0x2000, PERMS, HEAP);
}

TEST_CASE("HostMemory: Multiple placeholder unmap", "[common]") {
    HostMemory mem(BACKING_SIZE, VIRTUAL_SIZE);
    REQUIRE(mem.BackingBasePointer() != nullptr);
    mem.Map(0x0000, 0, 0x4000, PERMS, HEAP);
    mem.Map(0x4000, 0, 0x1b000, PERMS, HEAP);
    mem.Unmap(0x3000, 0x1c000, HEAP);
    mem.Map(0x3000, 0, 0x20000, PERMS, HEAP);
}

TEST_CASE("HostMemory: Unmap between placeholders", "[common]") {
    HostMemory mem(BACKING_SIZE, VIRTUAL_SIZE);
    REQUIRE(mem.BackingBasePointer() != nullptr);
    mem.Map(0x0000, 0, 0x4000, PERMS, HEAP);
    mem.Map(0x4000, 0, 0x4000, PERMS, HEAP);
    mem.Unmap(0x2000, 0x4000, HEAP);
    mem.Map(0x2000, 0, 0x4000, PERMS, HEAP);
}

TEST_CASE("HostMemory: Unmap to origin", "[common]") {
    HostMemory mem(BACKING_SIZE, VIRTUAL_SIZE);
    REQUIRE(mem.BackingBasePointer() != nullptr);
    mem.Map(0x4000, 0, 0x4000, PERMS, HEAP);
    mem.Map(0x8000, 0, 0x4000, PERMS, HEAP);
    mem.Unmap(0x4000, 0x4000, HEAP);
    mem.Map(0, 0, 0x4000, PERMS, HEAP);
    mem.Map(0x4000, 0, 0x4000, PERMS, HEAP);
}

TEST_CASE("HostMemory: Unmap to right", "[common]") {
    HostMemory mem(BACKING_SIZE, VIRTUAL_SIZE);
    REQUIRE(mem.BackingBasePointer() != nullptr);
    mem.Map(0x4000, 0, 0x4000, PERMS, HEAP);
    mem.Map(0x8000, 0, 0x4000, PERMS, HEAP);
    mem.Unmap(0x8000, 0x4000, HEAP);
    mem.Map(0x8000, 0, 0x4000, PERMS, HEAP);
}

TEST_CASE("HostMemory: Partial right unmap check bindings", "[common]") {
    HostMemory mem(BACKING_SIZE, VIRTUAL_SIZE);
    REQUIRE(mem.BackingBasePointer() != nullptr);
    mem.Map(0x4000, 0x10000, 0x4000, PERMS, HEAP);

    volatile u8* const ptr = mem.VirtualBasePointer() + 0x4000;
    ptr[0x1000] = 17;

    mem.Unmap(0x6000, 0x2000, HEAP);

    REQUIRE(ptr[0x1000] == 17);
}

TEST_CASE("HostMemory: Partial left unmap check bindings", "[common]") {
    HostMemory mem(BACKING_SIZE, VIRTUAL_SIZE);
    REQUIRE(mem.BackingBasePointer() != nullptr);
    mem.Map(0x4000, 0x10000, 0x4000, PERMS, HEAP);

    volatile u8* const ptr = mem.VirtualBasePointer() + 0x4000;
    ptr[0x3000] = 19;
    ptr[0x3fff] = 12;

    mem.Unmap(0x4000, 0x2000, HEAP);

    REQUIRE(ptr[0x3000] == 19);
    REQUIRE(ptr[0x3fff] == 12);
}

TEST_CASE("HostMemory: Partial middle unmap check bindings", "[common]") {
    HostMemory mem(BACKING_SIZE, VIRTUAL_SIZE);
    REQUIRE(mem.BackingBasePointer() != nullptr);
    mem.Map(0x4000, 0x10000, 0x4000, PERMS, HEAP);

    volatile u8* const ptr = mem.VirtualBasePointer() + 0x4000;
    ptr[0x0000] = 19;
    ptr[0x3fff] = 12;

    mem.Unmap(0x1000, 0x2000, HEAP);

    REQUIRE(ptr[0x0000] == 19);
    REQUIRE(ptr[0x3fff] == 12);
}

TEST_CASE("HostMemory: Partial sparse middle unmap and check bindings", "[common]") {
    HostMemory mem(BACKING_SIZE, VIRTUAL_SIZE);
    REQUIRE(mem.BackingBasePointer() != nullptr);
    mem.Map(0x4000, 0x10000, 0x2000, PERMS, HEAP);
    mem.Map(0x6000, 0x20000, 0x2000, PERMS, HEAP);

    volatile u8* const ptr = mem.VirtualBasePointer() + 0x4000;
    ptr[0x0000] = 19;
    ptr[0x3fff] = 12;

    mem.Unmap(0x5000, 0x2000, HEAP);

    REQUIRE(ptr[0x0000] == 19);
    REQUIRE(ptr[0x3fff] == 12);
}

#ifdef _WIN32
TEST_CASE("HostMemory: backing is views of BackingViewSize back to back; ranges across views work",
          "[common][host_memory]") {
    constexpr size_t View = HostMemory::BackingViewSize;
    u8* address{};
    {
        HostMemory mem(2 * View + 1_MiB, VIRTUAL_SIZE);
        u8* const backing = mem.BackingBasePointer();
        REQUIRE(backing != nullptr);
        REQUIRE(mem.VirtualBasePointer() != nullptr);
        address = backing;

        MEMORY_BASIC_INFORMATION region{};
        for (const size_t offset : {size_t{0}, View - 4_KiB, View, 2 * View, 2 * View + 4_KiB}) {
            REQUIRE(VirtualQuery(backing + offset, &region, sizeof(region)) == sizeof(region));
            REQUIRE(region.AllocationBase == backing + offset / View * View);
            REQUIRE(region.State == MEM_COMMIT);
        }

        for (size_t i = 0; i < 64; ++i) {
            backing[View - 32 + i] = static_cast<u8>(i + 1);
        }
        mem.Map(0x100000, View - 64_KiB, 128_KiB, PERMS, HEAP);
        {
            const Settings::ColdHintMode previous = Common::ColdHintModeInEffect();
            Common::OverrideColdHintMode(Settings::ColdHintMode::Always);
            SCOPE_EXIT {
                Common::OverrideColdHintMode(previous);
            };
            REQUIRE(mem.HintCold(View - 64_KiB, 128_KiB, 0x100000) ==
                    Common::ColdHintAction::PagedOut);
        }
        volatile u8* const guest = mem.VirtualBasePointer() + 0x100000 + 64_KiB - 32;
        for (size_t i = 0; i < 64; ++i) {
            REQUIRE(guest[i] == static_cast<u8>(i + 1));
        }
        guest[40] = 0xaa;
        REQUIRE(backing[View + 8] == 0xaa);

        backing[2 * View] = 5;
        REQUIRE(backing[2 * View] == 5);
        mem.Unmap(0x100000, 128_KiB, HEAP);
    }
    MEMORY_BASIC_INFORMATION region{};
    REQUIRE(VirtualQuery(address, &region, sizeof(region)) == sizeof(region));
    REQUIRE(region.State == MEM_FREE);
    REQUIRE(region.RegionSize >= 2 * View + 1_MiB);
}
#endif

#ifdef __linux__
TEST_CASE("HostMemory: pinned host ranges are not punched", "[common]") {
    constexpr size_t BackingSize = 1_MiB;
    constexpr size_t VirtualSize = 64_MiB;
    HostMemory mem(BackingSize, VirtualSize);
    REQUIRE(mem.BackingBasePointer() != nullptr);
    u8* const base = mem.BackingBasePointer();
#ifdef __OHOS__
    base[0] = 0xff;
    REQUIRE_FALSE(mem.IsBackingHole(0, 4096));
    REQUIRE(mem.PinHostRange(base, 4096));
    mem.MarkDirty(0, 64_KiB);
    mem.ClearBackingRegion(0, 64_KiB, 0);
    REQUIRE_FALSE(mem.IsBackingHole(0, 4096));
    REQUIRE(base[0] == 0);
    mem.UnpinHostRange(base, 4096);
    base[0] = 0xff;
    mem.MarkDirty(0, 64_KiB);
    mem.ClearBackingRegion(0, 64_KiB, 0);
    REQUIRE(mem.IsBackingHole(0, 4096));
    REQUIRE(base[0] == 0);
#else
    int pipe_fds[2];
    REQUIRE(pipe(pipe_fds) == 0);

    constexpr u8 Pattern[8] = {'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H'};
    std::memcpy(base, Pattern, sizeof(Pattern));
    iovec iov{.iov_base = base, .iov_len = 4096};
    REQUIRE(vmsplice(pipe_fds[1], &iov, 1, SPLICE_F_GIFT) == 4096);
    REQUIRE(mem.PinHostRange(base, 4096));

    mem.MarkDirty(0, 64_KiB);
    mem.ClearBackingRegion(0, 64_KiB, 0);

    REQUIRE(base[0] == 0);
    u8 observed[8]{};
    REQUIRE(read(pipe_fds[0], observed, sizeof(observed)) ==
            static_cast<ssize_t>(sizeof(observed)));
    for (const u8 byte : observed) {
        REQUIRE(byte == 0);
    }

    mem.UnpinHostRange(base, 4096);
    close(pipe_fds[0]);
    close(pipe_fds[1]);
#endif
}
#endif
