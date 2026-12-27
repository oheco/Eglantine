// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

/* This file is part of the dynarmic project.
 * Copyright (c) 2019 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include <signal.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>

#include "common/container/unordered_map.h"
#include <fmt/format.h>
#include <sys/mman.h>
#if defined(__OHOS__) && defined(ARCHITECTURE_arm64)
#    include <pthread.h>
#    include <sched.h>
#    include <unistd.h>
#endif

#include "common/assert.h"
#include "common/logging.h"
#include "common/common_types.h"
#include "dynarmic/backend/exception_handler.h"
#include "dynarmic/common/context.h"
#if defined(ARCHITECTURE_x86_64)
#    include "dynarmic/backend/x64/block_of_code.h"
#elif defined(ARCHITECTURE_arm64)
#    include <oaknut/code_block.hpp>
#    include "dynarmic/backend/arm64/abi.h"
#elif defined(ARCHITECTURE_riscv64)
#    include "dynarmic/backend/riscv64/code_block.h"
#elif defined(ARCHITECTURE_loongarch64)
#    include "dynarmic/backend/loongarch64/code_block.h"
#else
#    error "Invalid architecture"
#endif

namespace Dynarmic::Backend {

#if defined(__OHOS__) && defined(ARCHITECTURE_arm64)
namespace {

using FaultHandler = decltype(sigaction::sa_sigaction);
using SimpleHandler = decltype(sigaction::sa_handler);
using SiteWord = std::atomic<u64>;

struct FaultRegion {
    u64 start;
    std::size_t size;
    SiteWord* sites;
};

using RegionSlot = std::atomic<FaultRegion*>;
static_assert(RegionSlot::is_always_lock_free && SiteWord::is_always_lock_free);
static_assert(std::atomic<FaultHandler>::is_always_lock_free && std::atomic<SimpleHandler>::is_always_lock_free);

constexpr std::size_t BytesPerWord = 64 * sizeof(u32);
RegionSlot regions[64]{};
SiteWord readers{};
std::mutex region_mutex;
std::size_t registered_regions{};
struct sigaction previous_action{};
std::atomic<FaultHandler> forward_handler{};
std::atomic<SimpleHandler> forward_simple{};

void HandleFault(int sig, siginfo_t* info, void* context) {
    if (info && (info->si_code == SEGV_ACCERR || info->si_code == SEGV_MAPERR)) {
        auto& state = static_cast<ucontext_t*>(context)->uc_mcontext;
        const u64 pc = state.pc;
        readers.fetch_add(1);
        for (auto& slot : regions) {
            const auto* region = slot.load();
            if (!region || pc - region->start >= region->size || (pc & 3) != 0) {
                continue;
            }
            const u64 offset = pc - region->start;
            const u64 word = region->sites[offset / BytesPerWord].load(std::memory_order_relaxed);
            if ((word & (u64{1} << ((offset / sizeof(u32)) % 64))) != 0) {
                state.regs[Arm64::Xscratch0.index()] = pc;
                state.pc = region->start;
                readers.fetch_sub(1);
                return;
            }
            break;
        }
        readers.fetch_sub(1);
    }
    if (auto handler = forward_handler.load()) {
        handler(sig, info, context);
        return;
    }
    if (auto handler = forward_simple.load()) {
        handler(sig);
        return;
    }
    struct sigaction action{};
    action.sa_handler = SIG_DFL;
    if (sigaction(sig, &action, nullptr) != 0 || raise(sig) != 0) {
        _exit(128 + sig);
    }
}

bool InstallHandler() {
    struct sigaction action{};
    if (sigaction(SIGSEGV, nullptr, &action) != 0) {
        return false;
    }
    if (registered_regions != 0) {
        return action.sa_sigaction == HandleFault;
    }
    if (action.sa_handler == SIG_IGN || (action.sa_flags & (SA_RESETHAND | SA_NODEFER)) || action.sa_sigaction == HandleFault) {
        return false;
    }
    previous_action = action;
    forward_handler.store((action.sa_flags & SA_SIGINFO) ? action.sa_sigaction : nullptr);
    forward_simple.store((action.sa_flags & SA_SIGINFO) ? nullptr : action.sa_handler);
    action.sa_flags |= SA_SIGINFO | SA_ONSTACK;
    action.sa_sigaction = HandleFault;
    struct sigaction displaced{};
    if (sigaction(SIGSEGV, &action, &displaced) != 0) {
        return false;
    }
    if (previous_action.sa_handler != displaced.sa_handler || previous_action.sa_flags != displaced.sa_flags) {
        if (sigaction(SIGSEGV, &displaced, nullptr) != 0) {
            std::terminate();
        }
        return false;
    }
    return true;
}

}

struct ExceptionHandler::Impl {
    explicit Impl(u64 start, std::size_t size)
            : sites{new (std::nothrow) SiteWord[(size + BytesPerWord - 1) / BytesPerWord]{}},
              region{start, size, sites.get()} {
        sigset_t mask;
        if (!sites || pthread_sigmask(SIG_SETMASK, nullptr, &mask) != 0 || sigismember(&mask, SIGSEGV) != 0) {
            return;
        }
        std::scoped_lock lock{region_mutex};
        for (auto& candidate : regions) {
            if (candidate.load()) {
                continue;
            }
            if (!InstallHandler()) {
                return;
            }
            candidate.store(&region);
            slot = &candidate;
            ++registered_regions;
            return;
        }
    }

    ~Impl() {
        if (!slot) {
            return;
        }
        std::scoped_lock lock{region_mutex};
        slot->store(nullptr);
        while (readers.load() != 0) {
            sched_yield();
        }
        if (--registered_regions == 0) {
            struct sigaction current{};
            if (sigaction(SIGSEGV, nullptr, &current) != 0 ||
                (current.sa_sigaction == HandleFault && sigaction(SIGSEGV, &previous_action, nullptr) != 0)) {
                std::terminate();
            }
        }
    }

    std::unique_ptr<SiteWord[]> sites;
    FaultRegion region;
    RegionSlot* slot{};
};

ExceptionHandler::ExceptionHandler() = default;
ExceptionHandler::~ExceptionHandler() = default;

void ExceptionHandler::Register(oaknut::CodeBlock& mem, std::size_t size) {
    impl = std::make_unique<Impl>(std::bit_cast<u64>(mem.ptr()), size);
}

bool ExceptionHandler::SupportsFastmem() const noexcept {
    return impl && impl->slot;
}

void ExceptionHandler::MarkFastmemSite(u64 pc) noexcept {
    const u64 offset = pc - impl->region.start;
    ASSERT(offset < impl->region.size && (offset & 3) == 0);
    auto& word = impl->sites[offset / BytesPerWord];
    word.store(word.load(std::memory_order_relaxed) | (u64{1} << ((offset / sizeof(u32)) % 64)), std::memory_order_relaxed);
}

void ExceptionHandler::ClearFastmemSites(std::size_t code_size) noexcept {
    if (SupportsFastmem()) {
        for (std::size_t i = 0; i < (code_size + BytesPerWord - 1) / BytesPerWord; ++i) {
            impl->sites[i].store(0, std::memory_order_relaxed);
        }
    }
}

#else
namespace {

struct CodeBlockInfo {
    u64 size;
    std::function<FakeCall(u64)> cb;
};

class SigHandler {
    auto FindCodeBlockInfo(u64 offset) noexcept {
        return std::find_if(code_block_infos.begin(), code_block_infos.end(), [&](auto const& e) {
            return e.first <= offset && e.first + e.second.size > offset;
        });
    }

    ::Common::unordered_map<u64, CodeBlockInfo> code_block_infos;
    std::shared_mutex code_block_infos_mutex;
    struct sigaction old_sa_segv;
    struct sigaction old_sa_bus;
    std::unique_ptr<uint8_t[]> signal_stack_memory;
    bool supports_fast_mem = true;
public:
    SigHandler() noexcept {
        auto const stack_size = std::max<size_t>(SIGSTKSZ, 2 * 1024 * 1024);
        signal_stack_memory = std::make_unique<uint8_t[]>(stack_size);

        stack_t signal_stack{};
        signal_stack.ss_sp = signal_stack_memory.get();
        signal_stack.ss_size = stack_size;
        signal_stack.ss_flags = 0;
        if (sigaltstack(&signal_stack, nullptr) != 0) {
            fmt::print(stderr, "dynarmic: POSIX SigHandler: init failure at sigaltstack\n");
            supports_fast_mem = false;
            return;
        }

        struct sigaction sa{};
        sa.sa_handler = nullptr;
        sa.sa_sigaction = &SigHandler::SigAction;
        sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
        sigemptyset(&sa.sa_mask);
        if (sigaction(SIGSEGV, &sa, &old_sa_segv) != 0) {
            fmt::print(stderr, "dynarmic: POSIX SigHandler: could not set SIGSEGV handler\n");
            supports_fast_mem = false;
            return;
        }
#if defined(__APPLE__)
        if (sigaction(SIGBUS, &sa, &old_sa_bus) != 0) {
            fmt::print(stderr, "dynarmic: POSIX SigHandler: could not set SIGBUS handler\n");
            supports_fast_mem = false;
            return;
        }
#endif
    }

    void AddCodeBlock(u64 offset, CodeBlockInfo cbi) noexcept {
        std::unique_lock guard(code_block_infos_mutex);
        code_block_infos.insert_or_assign(offset, cbi);
    }
    void RemoveCodeBlock(u64 offset) noexcept {
        std::unique_lock guard(code_block_infos_mutex);
        code_block_infos.erase(offset);
    }

    [[nodiscard]] inline bool SupportsFastmem() const noexcept {
        return supports_fast_mem;
    }

    static void RegisterHandler();
    static void SigAction(int sig, siginfo_t* info, void* raw_context);
};

std::optional<SigHandler> sig_handler;

void SigHandler::RegisterHandler() {
    if (!sig_handler) {
        sig_handler.emplace();
    }
}

void SigHandler::SigAction(int sig, siginfo_t* info, void* raw_context) {
    DEBUG_ASSERT(sig == SIGSEGV || sig == SIGBUS);
    CTX_DECLARE(raw_context);
    {
        std::shared_lock guard(sig_handler->code_block_infos_mutex);
        if (auto const iter = sig_handler->FindCodeBlockInfo(CTX_PC); iter != sig_handler->code_block_infos.end()) {
            FakeCall fc = iter->second.cb(CTX_PC);
#if defined(ARCHITECTURE_x86_64)
            CTX_SP -= sizeof(u64);
            *std::bit_cast<u64*>(CTX_SP) = fc.ret_rip;
            CTX_PC = fc.call_rip;
#elif defined(ARCHITECTURE_arm64)
            CTX_PC = fc.call_pc;
#elif defined(ARCHITECTURE_riscv64)
            CTX_PC = fc.call_sepc;
#elif defined(ARCHITECTURE_loongarch64)
            CTX_PC = fc.call_pc;
#else
            ASSERT(false);
#endif
            return;
        }
    }
    LOG_ERROR(Core, "Unhandled {} at {:#018x}\n", sig == SIGSEGV ? "SIGSEGV" : "SIGBUS", CTX_PC);

    struct sigaction* retry_sa = sig == SIGSEGV ? &sig_handler->old_sa_segv : &sig_handler->old_sa_bus;
    if (retry_sa->sa_flags & SA_SIGINFO) {
        retry_sa->sa_sigaction(sig, info, raw_context);
        return;
    }
    if (retry_sa->sa_handler == SIG_DFL) {
        signal(sig, SIG_DFL);
        return;
    }
    if (retry_sa->sa_handler == SIG_IGN) {
        return;
    }
    retry_sa->sa_handler(sig);
}

}

struct ExceptionHandler::Impl final {
    Impl(u64 offset_, u64 size_)
        : offset(offset_)
        , size(size_)
    {
        SigHandler::RegisterHandler();
    }

    void SetCallback(std::function<FakeCall(u64)> cb) {
        sig_handler->AddCodeBlock(offset, CodeBlockInfo{
            .size = size,
            .cb = cb
        });
    }

    ~Impl() {
        sig_handler->RemoveCodeBlock(offset);
    }

private:
    u64 offset;
    u64 size;
};

ExceptionHandler::ExceptionHandler() = default;
ExceptionHandler::~ExceptionHandler() = default;

#if defined(ARCHITECTURE_x86_64)
void ExceptionHandler::Register(X64::BlockOfCode& code) {
    impl = std::make_unique<Impl>(std::bit_cast<u64>(code.getCode()), code.GetTotalCodeSize());
}
#elif defined(ARCHITECTURE_arm64)
void ExceptionHandler::Register(oaknut::CodeBlock& mem, std::size_t size) {
    impl = std::make_unique<Impl>(std::bit_cast<u64>(mem.ptr()), size);
}
#elif defined(ARCHITECTURE_riscv64)
void ExceptionHandler::Register(RV64::CodeBlock& mem, std::size_t size) {
    impl = std::make_unique<Impl>(std::bit_cast<u64>(mem.ptr<u64>()), size);
}
#elif defined(ARCHITECTURE_loongarch64)
void ExceptionHandler::Register(LoongArch64::CodeBlock& mem, std::size_t size) {
    impl = std::make_unique<Impl>(std::bit_cast<u64>(mem.ptr<u64>()), size);
}
#else
#    error "Invalid architecture"
#endif

bool ExceptionHandler::SupportsFastmem() const noexcept {
    return bool(impl) && sig_handler->SupportsFastmem();
}

void ExceptionHandler::SetFastmemCallback(std::function<FakeCall(u64)> cb) {
    impl->SetCallback(cb);
}
#endif

}
