// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <cstdlib>
#include <memory>
#include <optional>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <thread>
#include <vector>
#include <catch2/catch_test_macros.hpp>
#include "common/cpu_features.h"
#include "common/host_memory.h"
#include "common/page_table.h"
#include "dynarmic/tests/A64/testenv.h"

extern "C" const u32 ohos_clock_image[0x3000 / sizeof(u32)];

TEST_CASE("OHOS A64 guest observes the selected console clock", "[ohos][dynarmic][nx2]") {
    struct ClockEnv final : A64TestEnv {
        void CallSVC(u32 value) override {
            svc = value;
            cpu->HaltExecution();
        }
        Dynarmic::A64::Jit* cpu{};
        u32 svc{};
    };
    constexpr u64 Base = (u64{1} << 39) - 0x7000;
    for (const u64 rate : {Common::WallClock::CNTFRQ, Common::WallClock::Switch2CNTFRQ}) {
        ClockEnv env;
        env.code_mem.assign(ohos_clock_image, ohos_clock_image + 0x1000 / sizeof(u32));
        env.code_mem_start_address = Base;
        env.ticks_left = 8192;
        Dynarmic::A64::UserConfig config{};
        config.callbacks = &env;
        config.code_cache_size = 8 * 1024 * 1024;
        config.cntfrq_el0 = static_cast<u32>(rate);
        Dynarmic::A64::Jit cpu{config};
        env.cpu = &cpu;
        cpu.SetPC(Base);
        cpu.Run();
        REQUIRE(env.svc == 7);
        CHECK(cpu.GetRegister(0) == rate);
        CHECK(env.MemoryRead(Base + 0x2000, sizeof(u64)) == rate);
        CHECK(env.modified_memory.size() == sizeof(u64) + 0x4000);
        for (u64 offset = 0; offset < 0x4000; offset += sizeof(u32)) {
            const u32 color = offset < 0x2000 ? 0xFF0000FF : 0xFF00FF00;
            REQUIRE(env.MemoryRead(Base + 0x3000 + offset, sizeof(u32)) == color);
        }
        CHECK_FALSE(env.code_mem_modified_by_guest);
    }
}

TEST_CASE("OHOS callback JIT preserves caller signal state", "[ohos][dynarmic]") {
    struct sigaction before{}, after{};
    stack_t original{}, current{};
    REQUIRE(sigaction(SIGSEGV, nullptr, &before) == 0);
    REQUIRE(sigaltstack(nullptr, &original) == 0);
    {
        A64TestEnv env;
        Dynarmic::A64::UserConfig config{};
        config.callbacks = &env;
        config.code_cache_size = 8 * 1024 * 1024;
        Dynarmic::A64::Jit cpu{config};
    }
    REQUIRE(sigaction(SIGSEGV, nullptr, &after) == 0);
    REQUIRE(sigaltstack(nullptr, &current) == 0);
    CHECK(before.sa_handler == after.sa_handler);
    CHECK(before.sa_flags == after.sa_flags);
    CHECK(original.ss_sp == current.ss_sp);
    CHECK(original.ss_size == current.ss_size);
}

TEST_CASE("OHOS A64 retranslation updates guest register and memory", "[ohos][dynarmic]") {
    constexpr u32 AddX0Immediate = 0x91000000;
    constexpr u32 StoreX0AtX1 = 0xf9000020;
    constexpr u32 LoadX2AtX1 = 0xf9400022;
    constexpr u32 BranchToSelf = 0x14000000;
    constexpr u64 Address = 0x4000;
    A64TestEnv env;
    env.code_mem = {AddX0Immediate | (37 << 10), StoreX0AtX1, LoadX2AtX1, BranchToSelf};
    Dynarmic::A64::UserConfig config{};
    config.callbacks = &env;
    config.code_cache_size = 8 * 1024 * 1024;
    Dynarmic::A64::Jit cpu{config};
    const auto run = [&](u64 expected) {
        cpu.SetPC(0);
        cpu.SetRegister(0, 5);
        cpu.SetRegister(1, Address);
        cpu.SetRegister(2, 0);
        env.ticks_left = env.code_mem.size();
        cpu.Run();
        CHECK(cpu.GetPC() == 3 * sizeof(u32));
        CHECK(cpu.GetRegister(0) == expected);
        CHECK(cpu.GetRegister(2) == expected);
        CHECK(env.MemoryRead(Address, sizeof(u64)) == expected);
        CHECK_FALSE(env.code_mem_modified_by_guest);
    };
    run(42);
    env.code_mem[0] = AddX0Immediate | (94 << 10);
    cpu.InvalidateCacheRange(0, sizeof(u32));
    run(99);
}

TEST_CASE("OHOS A64 indirect dispatch checks PC, FPCR, invalidation and stepping", "[ohos][dynarmic]") {
    struct BranchEnv final : A64TestEnv {
        std::optional<u32> MemoryReadCode(u64 address) override {
            if (address == 0) {
                ++reads_at_zero;
            }
            return A64TestEnv::MemoryReadCode(address);
        }
        unsigned reads_at_zero{};
    };
    constexpr u32 AddX0Immediate = 0x91000000;
    constexpr u32 BranchX1 = 0xd61f0020;
    constexpr u32 BranchLinkX1 = 0xd63f0020;
    constexpr u64 Alias = 0x4000;
    constexpr u64 Call = 2 * sizeof(u32);
    constexpr u64 Iterations = 32;
    for (const bool fast : {false, true}) {
        BranchEnv env;
        env.code_mem.resize(Alias / sizeof(u32) + 2);
        env.code_mem[0] = AddX0Immediate | (1 << 10);
        env.code_mem[1] = BranchX1;
        env.code_mem[2] = BranchLinkX1;
        env.code_mem[Alias / sizeof(u32)] = AddX0Immediate | (7 << 10);
        env.code_mem[Alias / sizeof(u32) + 1] = BranchX1;
        Dynarmic::A64::UserConfig config{};
        config.callbacks = &env;
        config.code_cache_size = 8 * 1024 * 1024;
        if (!fast) {
            config.optimizations &= ~Dynarmic::OptimizationFlag::FastDispatch;
        }
        Dynarmic::A64::Jit cpu{config};
        const auto run = [&](u64 address, u64 increment) {
            cpu.SetPC(Call);
            cpu.SetRegister(0, 0);
            cpu.SetRegister(1, address);
            env.ticks_left = 1 + 2 * Iterations;
            cpu.Run();
            REQUIRE(env.ticks_left == 0);
            REQUIRE(cpu.GetPC() == address);
            REQUIRE(cpu.GetRegister(0) == Iterations * increment);
            REQUIRE(cpu.GetRegister(30) == Call + sizeof(u32));
        };
        run(0, 1);
        run(Alias, 7);
        run(0, 1);
        REQUIRE(env.reads_at_zero == 1);
        cpu.SetFpcr(1U << 22);
        run(0, 1);
        REQUIRE(env.reads_at_zero == 2);
        env.code_mem[0] = AddX0Immediate | (11 << 10);
        cpu.InvalidateCacheRange(0, sizeof(u32));
        run(0, 11);
        cpu.SetFpcr(0);
        run(0, 11);
        env.code_mem[0] = AddX0Immediate | (3 << 10);
        cpu.ClearCache();
        run(0, 3);
        cpu.SetPC(Call);
        cpu.SetRegister(0, 0);
        REQUIRE(Dynarmic::Has(cpu.Step(), Dynarmic::HaltReason::Step));
        REQUIRE(cpu.GetPC() == 0);
        REQUIRE(cpu.GetRegister(0) == 0);
    }
}

TEST_CASE("OHOS A64 wall clock indirect dispatch honors a guest halt", "[ohos][dynarmic]") {
    struct StopEnv final : A64TestEnv {
        u64 MemoryRead(u64, size_t) override {
            if (++reads == 32) {
                cpu->HaltExecution();
            }
            return reads;
        }
        Dynarmic::A64::Jit* cpu{};
        u64 reads{};
    } env;
    constexpr u32 LoadX0AtX2 = 0xf9400040;
    constexpr u32 BranchX1 = 0xd61f0020;
    env.code_mem = {LoadX0AtX2, BranchX1};
    Dynarmic::A64::UserConfig config{};
    config.callbacks = &env;
    config.enable_cycle_counting = false;
    config.code_cache_size = 8 * 1024 * 1024;
    Dynarmic::A64::Jit cpu{config};
    env.cpu = &cpu;
    cpu.SetRegister(2, 0x4000);
    REQUIRE(Dynarmic::Has(cpu.Run(), Dynarmic::HaltReason::UserDefined1));
    CHECK(cpu.GetPC() == 0);
    CHECK(cpu.GetRegister(0) == 32);
    CHECK(env.reads == 32);
}

TEST_CASE("OHOS A64 fastmem protects page boundaries and recovers after a fault", "[ohos][dynarmic]") {
    constexpr size_t Page = 4096;
    constexpr u32 StoreX0AtX1 = 0xf9000020;
    constexpr u32 LoadX2AtX1 = 0xf9400022;
    constexpr u32 BranchToSelf = 0x14000000;
    const auto release = [](u8* ptr) { munmap(ptr, Page * 2); };
    auto* const base = static_cast<u8*>(mmap(nullptr, Page * 2, PROT_READ | PROT_WRITE,
                                             MAP_ANONYMOUS | MAP_PRIVATE, -1, 0));
    REQUIRE(static_cast<void*>(base) != MAP_FAILED);
    std::unique_ptr<u8, decltype(release)> arena{base, release};
    struct sigaction before{}, after{};
    stack_t original{}, current{};
    REQUIRE(sigaction(SIGSEGV, nullptr, &before) == 0);
    REQUIRE(sigaltstack(nullptr, &original) == 0);
    for (const bool recompile : {false, true}) {
        A64TestEnv env;
        env.code_mem_start_address = Page * 3;
        env.code_mem = {StoreX0AtX1, LoadX2AtX1, BranchToSelf};
        Dynarmic::A64::UserConfig config{};
        config.callbacks = &env;
        config.code_cache_size = 8 * 1024 * 1024;
        config.fastmem_pointer = reinterpret_cast<uintptr_t>(arena.get());
        config.fastmem_address_space_bits = 13;
        config.silently_mirror_fastmem = false;
        config.recompile_on_fastmem_failure = recompile;
        Dynarmic::A64::Jit cpu{config};
        const auto run = [&](u64 address, u64 value, bool fallback) {
            env.modified_memory.clear();
            env.ticks_left = env.code_mem.size();
            cpu.SetPC(env.code_mem_start_address);
            cpu.SetRegister(0, value);
            cpu.SetRegister(1, address);
            cpu.SetRegister(2, 0);
            cpu.Run();
            REQUIRE(cpu.GetRegister(2) == value);
            REQUIRE(env.modified_memory.size() == (fallback ? sizeof(u64) : 0));
        };
        run(0, 7, false);
        run(Page - sizeof(u64), 8, false);
        REQUIRE(base[0] == 7);
        REQUIRE(base[Page - sizeof(u64)] == 8);
        REQUIRE(mprotect(base + Page, Page, PROT_NONE) == 0);
        run(Page - 1, 0x1122334455667788ULL, true);
        REQUIRE(base[Page - 1] == 0);
        run(Page * 2, 10, true);
        run(u64{1} << 63, 11, true);
        run(0, 12, false);
        REQUIRE(base[0] == 12);
        run(Page, 13, true);
        REQUIRE(mprotect(base + Page, Page, PROT_READ | PROT_WRITE) == 0);
        run(Page, 14, recompile);
        if (!recompile) {
            CHECK(base[Page] == 14);
        }
        cpu.ClearCache();
        run(Page, 15, recompile);
    }
    REQUIRE(sigaction(SIGSEGV, nullptr, &after) == 0);
    REQUIRE(sigaltstack(nullptr, &current) == 0);
    CHECK(before.sa_handler == after.sa_handler);
    CHECK(before.sa_flags == after.sa_flags);
    CHECK(original.ss_sp == current.ss_sp);
    CHECK(original.ss_size == current.ss_size);
}

TEST_CASE("OHOS A64 fastmem isolates concurrent JIT faults and forwards host signals", "[ohos][dynarmic]") {
    constexpr size_t Page = 4096;
    const auto release = [](u8* ptr) { munmap(ptr, Page * 2); };
    auto* const base = static_cast<u8*>(mmap(nullptr, Page * 2, PROT_READ,
                                             MAP_ANONYMOUS | MAP_PRIVATE, -1, 0));
    REQUIRE(static_cast<void*>(base) != MAP_FAILED);
    std::unique_ptr<u8, decltype(release)> arena{base, release};
    REQUIRE(mprotect(base + Page, Page, PROT_NONE) == 0);
    static volatile sig_atomic_t forwarded;
    forwarded = 0;
    struct sigaction action{};
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    action.sa_sigaction = [](int sig, siginfo_t* info, void*) {
        if (!info || info->si_code > 0) {
            std::abort();
        }
        forwarded = sig;
    };
    struct sigaction prior{};
    REQUIRE(sigaction(SIGSEGV, &action, &prior) == 0);
    struct RestoreSignal {
        struct sigaction prior{};
        ~RestoreSignal() {
            sigaction(SIGSEGV, &prior, nullptr);
        }
    } restore{prior};
    struct ReadEnv final : A64TestEnv {
        u64 MemoryRead(u64 address, size_t size) override {
            sigset_t mask;
            if (pthread_sigmask(SIG_SETMASK, nullptr, &mask) != 0 || sigismember(&mask, SIGSEGV) != 0 ||
                address != Page || size != sizeof(u64)) {
                return 0;
            }
            return ++reads + tag;
        }
        u64 reads{};
        u64 tag{};
    };
    constexpr u32 LoadX2AtX1 = 0xf9400022;
    constexpr u32 BranchX0 = 0xd61f0000;
    Dynarmic::A64::UserConfig config{};
    config.code_cache_size = 8 * 1024 * 1024;
    config.fastmem_pointer = reinterpret_cast<uintptr_t>(arena.get());
    config.fastmem_address_space_bits = 13;
    config.silently_mirror_fastmem = false;
    std::array<bool, 6> passed{};
    {
        A64TestEnv host;
        config.callbacks = &host;
        Dynarmic::A64::Jit cpu{config};
        REQUIRE(raise(SIGSEGV) == 0);
        REQUIRE(forwarded == SIGSEGV);
        std::array<std::thread, 6> workers;
        for (size_t i = 0; i < workers.size(); ++i) {
            workers[i] = std::thread{[config, &passed, i]() mutable {
                ReadEnv env;
                env.code_mem = {LoadX2AtX1, BranchX0};
                env.tag = i * 100;
                config.callbacks = &env;
                config.recompile_on_fastmem_failure = (i % 2) != 0;
                Dynarmic::A64::Jit worker{config};
                worker.SetRegister(1, Page);
                env.ticks_left = 128;
                worker.Run();
                passed[i] = env.reads == 64 && worker.GetRegister(2) == env.tag + 64;
            }};
        }
        for (auto& worker : workers) {
            worker.join();
        }
    }
    for (const bool ok : passed) {
        REQUIRE(ok);
    }
    struct sigaction current{};
    REQUIRE(sigaction(SIGSEGV, nullptr, &current) == 0);
    CHECK(current.sa_sigaction == action.sa_sigaction);
}

TEST_CASE("OHOS A64 keeps all 39 guest bits without a contiguous fastmem arena", "[ohos][dynarmic]") {
    constexpr size_t Page = 4096;
    constexpr size_t GuestSize = size_t{1} << 39;
    constexpr size_t EntryCount = GuestSize / Page;
    Common::HostMemory memory{2 * Page, GuestSize};
    auto* const backing = memory.BackingBasePointer();
    REQUIRE(backing != nullptr);
    REQUIRE(static_cast<void*>(backing) != MAP_FAILED);
    Common::PageTable table;
    table.Resize(39, 12);
    REQUIRE(table.entries.size() == EntryCount);
    REQUIRE(table.entries.data() != nullptr);
    REQUIRE(static_cast<const void*>(table.entries.data()) != MAP_FAILED);
    auto& first = table.entries.GetAndFault(0);
    auto& last = table.entries.GetAndFault(EntryCount - 1);
    first.Store(false, Common::PageType::Memory, 1, reinterpret_cast<uintptr_t>(backing));
    last.Store(false, Common::PageType::Memory, 1025,
               reinterpret_cast<uintptr_t>(backing + Page) - (GuestSize - Page));
    constexpr u32 StoreX0AtX1 = 0xf9000020;
    constexpr u32 LoadX2AtX1 = 0xf9400022;
    constexpr u32 BranchToSelf = 0x14000000;
    A64TestEnv env;
    env.code_mem_start_address = 3 * Page;
    env.code_mem = {StoreX0AtX1, LoadX2AtX1, BranchToSelf};
    Dynarmic::A64::UserConfig config{};
    config.callbacks = &env;
    config.code_cache_size = 8 * 1024 * 1024;
    config.page_table = reinterpret_cast<void**>(
        const_cast<Common::PageTable::PageEntryData*>(table.entries.data()));
    config.page_table_address_space_bits = table.GetAddressSpaceBits();
    config.page_table_pointer_mask = Common::PageTable::ATTRIBUTE_MASK;
    config.page_table_marked_bit = 0;
    config.detect_misaligned_access_via_page_table = 16 | 32 | 64 | 128;
    config.only_detect_misalignment_via_page_table_on_page_boundary = true;
    if (reinterpret_cast<uintptr_t>(backing + memory.BackingSize()) < GuestSize) {
        config.page_table_sign_extension = Common::PageTable::SIGN_BIT;
    }
    config.absolute_offset_page_table = true;
    config.silently_mirror_page_table = false;
    Dynarmic::A64::Jit cpu{config};
    const auto store = [&](u64 address, u64 value) {
        cpu.SetPC(env.code_mem_start_address);
        cpu.SetRegister(0, value);
        cpu.SetRegister(1, address);
        cpu.SetRegister(2, 0);
        env.ticks_left = env.code_mem.size();
        cpu.Run();
        REQUIRE(cpu.GetRegister(2) == value);
    };
    store(Page - sizeof(u64), 42);
    store(GuestSize - sizeof(u64), 99);
    CHECK(backing[Page - sizeof(u64)] == 42);
    CHECK(backing[2 * Page - sizeof(u64)] == 99);
    CHECK(env.modified_memory.empty());
    last.MarkRasterizerCached();
    store(GuestSize - sizeof(u64), 100);
    CHECK(backing[2 * Page - sizeof(u64)] == 99);
    CHECK(env.MemoryRead(GuestSize - sizeof(u64), sizeof(u64)) == 100);
    CHECK(env.modified_memory.size() == sizeof(u64));
    store(Page - sizeof(u64) - 1, 23);
    CHECK(backing[Page - sizeof(u64) - 1] == 23);
    CHECK(env.modified_memory.size() == sizeof(u64));
    for (const u64 address : {Page - 1, Page, GuestSize, GuestSize + Page - sizeof(u64), u64{1} << 63}) {
        env.modified_memory.clear();
        store(address, 0x1122334455667788ULL);
        CHECK(env.modified_memory.size() == sizeof(u64));
        CHECK(env.MemoryRead(address, sizeof(u64)) == 0x1122334455667788ULL);
        CHECK(backing[0] == 0);
        CHECK(backing[Page - 1] == 0);
        CHECK(backing[Page] == 0);
    }
}
