// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <memory>
#include <mutex>
#include <new>
#include <pthread.h>
#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>
#include "core/arm/nce/arm_nce_asm_definitions.h"

namespace Core::NCE {

inline thread_local constinit std::atomic<void*> entering_guest{};
static_assert(std::atomic<void*>::is_always_lock_free);

struct alignas(16) ThreadSlot {
    std::atomic<void*> host{};
    std::atomic<void*> guest{};
};
static_assert(sizeof(ThreadSlot) == 16 && offsetof(ThreadSlot, guest) == 8);
inline constinit std::array<ThreadSlot, 16> thread_slots{};

inline ThreadSlot* ActiveSlot() {
    const auto host = __builtin_thread_pointer();
    for (auto& slot : thread_slots) {
        if (slot.host.load(std::memory_order_acquire) == host) {
            return &slot;
        }
    }
    return nullptr;
}

inline void* ActiveThread() {
    auto* slot = ActiveSlot();
    return slot ? slot->guest.load(std::memory_order_relaxed) : nullptr;
}

class ScopedHostFp {
public:
    ScopedHostFp() {
        asm volatile("mrs %0, fpcr\n"
                     "mrs %1, fpsr"
                     : "=r"(fpcr), "=r"(fpsr) : : "memory");
    }

    ~ScopedHostFp() {
        asm volatile("msr fpcr, %0\n"
                     "msr fpsr, %1"
                     : : "r"(fpcr), "r"(fpsr) : "memory");
    }

private:
    std::uint64_t fpcr, fpsr;
};

class SignalThread {
public:
    static constexpr std::array Signals{ReturnToRunCodeByExceptionLevelChangeSignal,
                                        BreakFromRunCodeSignal, GuestAlignmentFaultSignal,
                                        GuestAccessFaultSignal, GuestIllegalInstructionSignal};
    using Handlers = std::array<decltype(sigaction::sa_sigaction), Signals.size()>;

    static bool Available() {
        std::scoped_lock guard{mutex};
        return CanInstall();
    }

    static void Forward(int sig, siginfo_t* info, void* context) {
        for (std::size_t i = 0; i < Signals.size(); ++i) {
            if (Signals[i] != sig) {
                continue;
            }
            const auto& original = prior[i];
            if (original.sa_handler == SIG_DFL) {
                if (sigaction(sig, &original, nullptr) != 0 || raise(sig) != 0) {
                    std::abort();
                }
                return;
            }
            original.sa_sigaction(sig, info, context);
            return;
        }
        std::abort();
    }

    bool Attach(const Handlers& handlers) {
        std::scoped_lock guard{mutex};
        if (!CanInstall() || (users != 0 && handlers != installed)) {
            return false;
        }
        if (stack) {
            stack_t current{};
            return sigaltstack(nullptr, &current) == 0 && current.ss_sp == stack.get() &&
                   current.ss_size >= StackSize;
        }
        ThreadSlot* available{};
        for (auto& candidate : thread_slots) {
            if (!candidate.host.load() && !available) {
                available = &candidate;
            } else if (candidate.host.load() == __builtin_thread_pointer()) {
                return false;
            }
        }
        if (!available) {
            return false;
        }
        auto buffer = std::unique_ptr<unsigned char[]>{new (std::nothrow) unsigned char[StackSize]};
        if (!buffer) {
            return false;
        }
        stack_t next{};
        next.ss_sp = buffer.get();
        next.ss_size = StackSize;
        if (sigaltstack(&next, &previous_stack) != 0) {
            return false;
        }
        if (users == 0 && !Install(handlers)) {
            if (sigaltstack(&previous_stack, nullptr) != 0) {
                std::terminate();
            }
            return false;
        }
        stack = std::move(buffer);
        slot = available;
        slot->host.store(__builtin_thread_pointer(), std::memory_order_release);
        ++users;
        return true;
    }

    void SetActive(void* params) {
        slot->guest.store(params, std::memory_order_relaxed);
    }

    ~SignalThread() {
        if (stack) {
            std::scoped_lock guard{mutex};
            slot->guest.store(nullptr);
            slot->host.store(nullptr);
            if (--users == 0) {
                Restore(Signals.size());
            }
            stack_t current{};
            if (sigaltstack(nullptr, &current) != 0 ||
                (current.ss_sp == stack.get() && sigaltstack(&previous_stack, nullptr) != 0)) {
                std::terminate();
            }
        }
    }

private:
    static bool Compatible(int sig, const struct sigaction& action) {
        if (action.sa_handler == SIG_DFL) {
            return true;
        }
        if (sig == ReturnToRunCodeByExceptionLevelChangeSignal || sig == BreakFromRunCodeSignal) {
            return false;
        }
        return action.sa_handler != SIG_IGN && (action.sa_flags & SA_SIGINFO) &&
               !(action.sa_flags & (SA_RESETHAND | SA_NODEFER));
    }

    static bool CanInstall() {
        sigset_t mask;
        stack_t current{};
        if (pthread_sigmask(SIG_SETMASK, nullptr, &mask) != 0 ||
            sigaltstack(nullptr, &current) != 0 || (current.ss_flags & SS_ONSTACK) ||
            syscall(SYS_tkill, gettid(), 0) != 0 || syscall(SYS_tgkill, getpid(), gettid(), 0) != 0) {
            return false;
        }
        for (std::size_t i = 0; i < Signals.size(); ++i) {
            struct sigaction action{};
            if (sigismember(&mask, Signals[i]) != 0 || sigaction(Signals[i], nullptr, &action) != 0 ||
                (users == 0 ? !Compatible(Signals[i], action) : action.sa_sigaction != installed[i])) {
                return false;
            }
        }
        return true;
    }

    static bool Install(const Handlers& handlers) {
        installed = handlers;
        for (std::size_t i = 0; i < Signals.size(); ++i) {
            if (sigaction(Signals[i], nullptr, &prior[i]) != 0 || !Compatible(Signals[i], prior[i])) {
                Restore(i);
                return false;
            }
            struct sigaction action{};
            action.sa_mask = prior[i].sa_mask;
            for (int sig : Signals) {
                sigaddset(&action.sa_mask, sig);
            }
            action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
            action.sa_sigaction = handlers[i];
            struct sigaction previous{};
            if (!handlers[i] || sigaction(Signals[i], &action, &previous) != 0) {
                Restore(i);
                return false;
            }
            if (prior[i].sa_handler != previous.sa_handler || prior[i].sa_flags != previous.sa_flags) {
                if (sigaction(Signals[i], &previous, nullptr) != 0) {
                    std::terminate();
                }
                Restore(i);
                return false;
            }
        }
        return true;
    }

    static void Restore(std::size_t count) {
        while (count != 0) {
            const auto i = --count;
            struct sigaction action{};
            if (sigaction(Signals[i], nullptr, &action) != 0 ||
                (action.sa_sigaction == installed[i] && sigaction(Signals[i], &prior[i], nullptr) != 0)) {
                std::terminate();
            }
        }
    }

    static constexpr std::size_t StackSize = 128 * 1024;
    static inline std::mutex mutex;
    static inline std::size_t users{};
    static inline Handlers installed{};
    static inline std::array<struct sigaction, Signals.size()> prior{};
    ThreadSlot* slot{};
    stack_t previous_stack{};
    std::unique_ptr<unsigned char[]> stack;
};

}
