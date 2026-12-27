// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <cerrno>
#include <cfenv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <signal.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>
#include "core/arm/nce/arm_nce_asm_definitions.h"
#include "core/arm/nce/ohos_signals.h"
#include "core/arm/nce/signal_context.h"

#ifdef EGLANTINE_NCE_CONTEXT_TEST
#include "core/arm/nce/guest_context.h"
#include "core/hle/kernel/k_thread.h"
#endif

namespace {

static_assert(sizeof(mcontext_t::__reserved) == 4096);
static_assert(sizeof(fpsimd_context) == 528);
alignas(16) unsigned char Stack[128 * 1024];
volatile sig_atomic_t seen_signal{};
volatile sig_atomic_t signal_code{};

void Require(bool ok, const char* operation) {
    if (!ok) {
        std::fprintf(stderr, "FAIL %s errno=%d\n", operation, errno);
        std::exit(EXIT_FAILURE);
    }
}

void HandleSignal(int sig, siginfo_t* info, void* raw) {
    auto& context = static_cast<ucontext_t*>(raw)->uc_mcontext;
    const auto location = reinterpret_cast<uintptr_t>(&raw);
    const auto base = reinterpret_cast<uintptr_t>(Stack);
    auto* state = Core::NCE::FindFloatingPointState(context);
    if (location >= base && location - base < sizeof(Stack) && state && context.sp && context.pc &&
        context.regs[9] == 0x1234) {
        signal_code = info->si_code;
        seen_signal = sig;
        context.regs[0] = 0x5678;
        state->vregs[0] = 0x9abc;
    }
}

void TestSignal(int sig) {
    struct sigaction action{};
    struct sigaction prior{};
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    action.sa_sigaction = HandleSignal;
    Require(sigemptyset(&action.sa_mask) == 0, "sigemptyset");
    Require(sigaction(sig, nullptr, &prior) == 0 && prior.sa_handler == SIG_DFL, "free signal");
    sigset_t mask;
    Require(pthread_sigmask(SIG_SETMASK, nullptr, &mask) == 0 && sigismember(&mask, sig) == 0,
            "unblocked signal");
    Require(sigaction(sig, &action, &prior) == 0, "sigaction");
    seen_signal = 0;
    register long value asm("x0") = gettid();
    register long number asm("x1") = sig;
    register long call asm("x8") = SYS_tkill;
    register long sentinel asm("x9") = 0x1234;
    long vector;
    asm volatile("movi v0.2d, #0\n"
                 "svc #0\n"
                 "fmov %1, d0"
                 : "+r"(value), "=r"(vector)
                 : "r"(number), "r"(call), "r"(sentinel)
                 : "v0", "memory", "cc");
    Require(sigaction(sig, &prior, nullptr) == 0, "restore action");
    std::printf("tkill sig=%d received=%d si_code=%d x0=%ld v0=%ld\n", sig, seen_signal,
                signal_code, value, vector);
    Require(seen_signal == sig && value == 0x5678 && vector == 0x9abc, "NCE signal round-trip");
}

void TestRecords() {
    mcontext_t sample{};
    const auto set = [&](std::size_t offset, _aarch64_ctx header) {
        auto* data = reinterpret_cast<std::byte*>(sample.__reserved);
        std::memcpy(data + offset, &header, sizeof(header));
    };
    const auto find = [&] { return Core::NCE::FindFloatingPointState(sample); };
    Require(!find(), "empty context");
    set(0, {ESR_MAGIC, 0});
    Require(!find(), "zero length");
    set(0, {ESR_MAGIC, 4096 + 16});
    Require(!find(), "oversized record");
    set(0, {ESR_MAGIC, 17});
    Require(!find(), "unaligned record");
    set(0, {ESR_MAGIC, 16});
    set(16, {FPSIMD_MAGIC, 16});
    Require(!find(), "short FPSIMD");
    set(16, {FPSIMD_MAGIC, sizeof(fpsimd_context)});
    Require(find() != nullptr, "second record");
}

void TestCounter(void (*work)()) {
    std::uint64_t frequency, start, end;
    const auto now = std::chrono::steady_clock::now();
    asm volatile("mrs %0, cntfrq_el0\n"
                 "isb\n"
                 "mrs %1, cntvct_el0"
                 : "=r"(frequency), "=r"(start));
    work();
    const auto elapsed = std::chrono::steady_clock::now() - now;
    asm volatile("isb\n"
                 "mrs %0, cntvct_el0"
                 : "=r"(end));
    std::printf("CNTFRQ_EL0=%llu Hz, CNTVCT_EL0 delta=%llu, wall=%lld us\n",
                static_cast<unsigned long long>(frequency), static_cast<unsigned long long>(end - start),
                static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count()));
    Require(frequency && end > start, "CNTVCT_EL0 advanced");
}

void TestRegistration() {
    using Core::NCE::SignalThread;
    sigset_t blocked, previous;
    sigemptyset(&blocked);
    sigaddset(&blocked, BreakFromRunCodeSignal);
    Require(pthread_sigmask(SIG_BLOCK, &blocked, &previous) == 0, "block interrupt");
    Require(!SignalThread::Available(), "rejected blocked signal");
    Require(pthread_sigmask(SIG_SETMASK, &previous, nullptr) == 0, "restore mask");

    struct sigaction action{};
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    action.sa_sigaction = [](int sig, siginfo_t* info, void*) {
        if (sig != SIGBUS || info->si_code != SI_TKILL) {
            std::abort();
        }
        seen_signal = sig;
    };
    struct sigaction prior{};
    Require(sigaction(SIGUSR2, &action, &prior) == 0, "reserve signal");
    Require(!SignalThread::Available(), "rejected occupied signal");
    Require(sigaction(SIGUSR2, &prior, nullptr) == 0, "release signal");
    Require(sigaction(SIGBUS, &action, &prior) == 0, "test host handler");

    SignalThread::Handlers handlers;
    handlers.fill(SignalThread::Forward);
    auto invalid = handlers;
    invalid.back() = nullptr;
    stack_t original{};
    Require(sigaltstack(nullptr, &original) == 0, "query initial altstack");
    for (int repeat = 0; repeat < 3; ++repeat) {
        {
            SignalThread thread;
            Require(!thread.Attach(invalid) && SignalThread::Available(), "rollback failed setup");
            Require(thread.Attach(handlers) && thread.Attach(handlers), "repeat registration");
            std::thread second([&] {
                SignalThread other;
                Require(other.Attach(handlers), "second thread");
            });
            second.join();
            seen_signal = 0;
            Require(raise(SIGBUS) == 0 && seen_signal == SIGBUS, "forwarded host signal");
        }
        stack_t current{};
        Require(sigaltstack(nullptr, &current) == 0 && current.ss_sp == original.ss_sp &&
                    current.ss_flags == original.ss_flags && current.ss_size == original.ss_size,
                "restored altstack");
        struct sigaction saved{};
        Require(sigaction(SIGBUS, nullptr, &saved) == 0 && saved.sa_sigaction == action.sa_sigaction &&
                    SignalThread::Available(),
                "restored host handler");
    }
    Require(sigaction(SIGBUS, &prior, nullptr) == 0, "restore SIGBUS");
    std::puts("PASS signal conflicts, rollback, concurrent setup, host forwarding and teardown");
}

#ifdef EGLANTINE_NCE_CONTEXT_TEST
extern "C" Core::HaltReason EnterGuest(int, void*)
    asm("_ZN4Core6ArmNce37ReturnToRunCodeByExceptionLevelChangeEiPv");
extern "C" void StartHandler(int, siginfo_t*, void*)
    asm("_ZN4Core6ArmNce50ReturnToRunCodeByExceptionLevelChangeSignalHandlerEiPvS1_");
extern "C" void StopHandler(int, siginfo_t*, void*)
    asm("_ZN4Core6ArmNce29BreakFromRunCodeSignalHandlerEiPvS1_");

[[gnu::naked]] void EmptyTask() {
    asm volatile("mrs x19, tpidr_el0\n"
                 "mov x0, #42\n"
                 "fmov d0, x0\n"
                 "mov x3, #0x400000\n"
                 "msr fpcr, x3\n"
                 "cmp x0, #42\n"
                 "mov w1, #1\n"
                 "stlr w1, [x2]\n"
                 "1: yield\n"
                 "b 1b");
}

void TestGuestEntry() {
    using Core::NCE::SignalThread;
    SignalThread signals;
    Require(signals.Attach({StartHandler, StopHandler, SignalThread::Forward, SignalThread::Forward,
                            SignalThread::Forward}),
            "NCE entry handlers");
    const auto tid = gettid();
    const auto host = __builtin_thread_pointer();
    const auto host_thread = pthread_self();
    const int rounding = std::fegetround();
    static thread_local int marker{};
    for (int repeat = 0; repeat < 3; ++repeat) {
        Kernel::KThread::NativeExecutionParameters params{};
        Core::GuestContext guest{};
        std::atomic<unsigned> started{};
        params.lock.store(SpinLockLocked);
        params.native_context = &guest;
        guest.sp = reinterpret_cast<uintptr_t>(Stack + sizeof(Stack));
        guest.pc = reinterpret_cast<uintptr_t>(&EmptyTask);
        guest.guest_begin = guest.pc;
        guest.guest_end = guest.pc + 64;
        guest.cpu_registers[2] = reinterpret_cast<uintptr_t>(&started);
        std::thread interrupt([&] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{3};
            while (started.load(std::memory_order_acquire) == 0) {
                Require(std::chrono::steady_clock::now() < deadline, "guest entry timeout");
                std::this_thread::yield();
            }
            Require(params.lock.exchange(SpinLockLocked) == SpinLockUnlocked, "interrupt lock");
            guest.esr_el1.store(static_cast<u64>(Core::HaltReason::BreakLoop));
            guest.interrupt_queued.store(true, std::memory_order_release);
            Require(syscall(SYS_tgkill, getpid(), tid, BreakFromRunCodeSignal) == 0, "interrupt");
        });
        marker = 0x1234 + repeat;
        Core::HaltReason result;
        {
            const Core::NCE::ScopedHostFp host_fp;
            signals.SetActive(&params);
            Require(raise(BreakFromRunCodeSignal) == 0 && Core::NCE::ActiveThread() == &params &&
                        guest.pc == reinterpret_cast<uintptr_t>(&EmptyTask),
                    "late interruption rejected before guest entry");
            signals.SetActive(nullptr);
            Core::NCE::entering_guest.store(&params);
            result = EnterGuest(tid, &params);
            Core::NCE::entering_guest.store(nullptr);
            Require(Core::NCE::ActiveThread() == nullptr, "native slot cleared before host return");
        }
        interrupt.join();
        Require(pthread_equal(host_thread, pthread_self()) && gettid() == tid &&
                    marker == 0x1234 + repeat && std::fegetround() == rounding,
                "host libc and FPCR");
        Require(result == Core::HaltReason::BreakLoop && !guest.interrupt_queued.load() &&
                    __builtin_thread_pointer() == host &&
                    guest.host_ctx.host_tpidr_el0 == host && guest.cpu_registers[0] == 42 &&
                    guest.cpu_registers[19] == reinterpret_cast<uintptr_t>(host) &&
                    guest.vector_registers[0][0] == 42 && guest.fpcr == 0x400000 &&
                    guest.pstate == 0x60000000 && guest.nzcv == guest.pstate,
                "NCE round-trip");
    }
    std::puts("PASS NCE assembly entry, cross-thread interruption, NZCV, FPCR, TLS and libc");
}
#endif

}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    for (const int sig : Core::NCE::SignalThread::Signals) {
        struct sigaction value{};
        Require(sigaction(sig, nullptr, &value) == 0, "query signal");
        std::printf("signal=%d default=%d ignored=%d flags=%x\n", sig, value.sa_handler == SIG_DFL,
                    value.sa_handler == SIG_IGN, static_cast<unsigned>(value.sa_flags));
    }
    Require(Core::NCE::SignalThread::Available(), "signals available");
    TestRecords();
    TestCounter(TestRegistration);
    uintptr_t before, during, after;
    asm volatile("mrs %0, tpidr_el0\n"
                 "msr tpidr_el0, %3\n"
                 "mrs %1, tpidr_el0\n"
                 "msr tpidr_el0, %0\n"
                 "mrs %2, tpidr_el0"
                 : "=&r"(before), "=&r"(during), "=r"(after)
                 : "r"(Stack)
                 : "memory");
    Require(before != 0 && before == after && during == reinterpret_cast<uintptr_t>(Stack),
            "TPIDR_EL0 round-trip");
    std::puts("PASS TPIDR_EL0 and bounded FPSIMD parser");
    stack_t previous{};
    stack_t stack{};
    stack.ss_sp = Stack;
    stack.ss_size = sizeof(Stack);
    Require(sigaltstack(&stack, &previous) == 0, "sigaltstack");
    TestSignal(ReturnToRunCodeByExceptionLevelChangeSignal);
    TestSignal(BreakFromRunCodeSignal);
    Require(sigaltstack(&previous, nullptr) == 0, "restore stack");
    std::puts("PASS NCE signal stack and integer/vector context");
#ifdef EGLANTINE_NCE_CONTEXT_TEST
    TestGuestEntry();
#endif
}
