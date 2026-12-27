// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2023 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cerrno>
#include <cinttypes>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <memory>

#include "common/settings.h"
#include "common/signal_chain.h"
#include "core/arm/nce/arm_nce.h"
#include "core/arm/nce/interpreter_visitor.h"
#ifdef __OHOS__
#include "core/arm/nce/ohos_signals.h"
#endif
#include "core/arm/nce/patcher.h"
#include "core/arm/nce/signal_context.h"
#include "core/core.h"
#include "core/device_memory.h"
#include "core/memory.h"

#include "core/hle/kernel/k_process.h"

#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace Core {

#ifdef __OHOS__
extern "C" void EglantineNceResumePoint();
extern "C" void EglantineNceLookup();
extern "C" void EglantineNceLookupStart();
extern "C" void EglantineNceLookupEnd();
extern "C" void EglantineNceLookupLimit();
extern "C" void* EglantineNceActiveThread() {
    return NCE::ActiveThread();
}
extern "C" void* EglantineNceInterruptedThread(ucontext_t* signal) {
    static_assert(std::atomic<bool>::is_always_lock_free);
    auto* params = static_cast<Kernel::KThread::NativeExecutionParameters*>(NCE::ActiveThread());
    if (!params || params->lock.load(std::memory_order_acquire) != SpinLockLocked) {
        return nullptr;
    }
    auto* ctx = static_cast<GuestContext*>(params->native_context);
    if (!ctx || !ctx->interrupt_queued.load(std::memory_order_acquire)) {
        return nullptr;
    }
    const auto& regs = signal->uc_mcontext;
    const bool guest = ctx->guest_begin <= regs.pc && regs.pc < ctx->guest_end;
    const bool lookup = reinterpret_cast<u64>(&EglantineNceLookup) <= regs.pc &&
                        regs.pc < reinterpret_cast<u64>(&EglantineNceLookupLimit);
    if (!guest && !lookup) {
        const auto& stack = signal->uc_stack;
        if (regs.sp - reinterpret_cast<u64>(stack.ss_sp) < stack.ss_size &&
            sigaddset(&signal->uc_sigmask, BreakFromRunCodeSignal) == 0 &&
            raise(BreakFromRunCodeSignal) == 0) {
            return nullptr;
        }
        ctx->esr_el1.fetch_or(static_cast<u64>(HaltReason::CodeGenerationFailure));
    }
    ctx->interrupt_queued.store(false, std::memory_order_relaxed);
    return params;
}
extern "C" void EglantineNceForwardSignal(int sig, siginfo_t* info, void* context) {
    NCE::SignalThread::Forward(sig, info, context);
}
#endif

namespace {

#ifndef __OHOS__
struct sigaction g_orig_bus_action;
struct sigaction g_orig_segv_action;
struct sigaction g_orig_ill_action;
using namespace Common::Literals;
constexpr u32 StackSize = 128_KiB;
#else
thread_local NCE::SignalThread signal_thread;
constexpr u64 GuestConditionFlags = 0xf0000000;
static_assert(static_cast<u64>(HaltReason::CodeGenerationFailure) == NceEntryFailed);
static_assert(offsetof(siginfo_t, si_code) == SignalCodeOffset && SI_TKILL == -ThreadSignalCode);
#endif

using NativeExecutionParameters = Kernel::KThread::NativeExecutionParameters;
static_assert(offsetof(NativeExecutionParameters, native_context) == TpidrEl0NativeContext);
static_assert(offsetof(NativeExecutionParameters, lock) == TpidrEl0Lock);
static_assert(offsetof(NativeExecutionParameters, magic) == TpidrEl0TlsMagic);

fpsimd_context* GetFloatingPointState(mcontext_t& host_ctx) {
    if (auto* state = NCE::FindFloatingPointState(host_ctx)) {
        return state;
    }
    std::abort();
}

}

void* ArmNce::RestoreGuestContext(void* raw_context) {
    auto& host_ctx = static_cast<ucontext_t*>(raw_context)->uc_mcontext;

    auto* tpidr = reinterpret_cast<NativeExecutionParameters*>(host_ctx.regs[9]);
#ifdef __OHOS__
    if (host_ctx.pc != reinterpret_cast<u64>(&EglantineNceResumePoint) || !tpidr ||
        tpidr != NCE::entering_guest.exchange(nullptr, std::memory_order_relaxed)) {
        NCE::SignalThread::Forward(ReturnToRunCodeByExceptionLevelChangeSignal, nullptr, raw_context);
        return nullptr;
    }
    auto* fpctx = NCE::FindFloatingPointState(host_ctx);
    auto* slot = NCE::ActiveSlot();
    if (!fpctx || !slot) {
        return nullptr;
    }
#else
    auto* fpctx = GetFloatingPointState(host_ctx);
#endif
    auto* guest_ctx = static_cast<GuestContext*>(tpidr->native_context);

    std::memcpy(guest_ctx->host_ctx.host_saved_vregs.data(), &fpctx->vregs[8],
                sizeof(guest_ctx->host_ctx.host_saved_vregs));
    std::memcpy(guest_ctx->host_ctx.host_saved_regs.data(), &host_ctx.regs[19],
                sizeof(guest_ctx->host_ctx.host_saved_regs));

    guest_ctx->host_ctx.host_sp = host_ctx.sp;

    host_ctx.sp = guest_ctx->sp;
    host_ctx.pc = guest_ctx->pc;
#ifdef __OHOS__
    host_ctx.pstate = (host_ctx.pstate & ~GuestConditionFlags) |
                      (guest_ctx->pstate & GuestConditionFlags);
#else
    host_ctx.pstate = guest_ctx->pstate;
#endif
    fpctx->fpcr = guest_ctx->fpcr;
    fpctx->fpsr = guest_ctx->fpsr;
    std::memcpy(host_ctx.regs, guest_ctx->cpu_registers.data(), sizeof(host_ctx.regs));
    std::memcpy(fpctx->vregs, guest_ctx->vector_registers.data(), sizeof(fpctx->vregs));
#ifdef __OHOS__
    slot->guest.store(tpidr, std::memory_order_release);
#endif

    return tpidr;
}

void ArmNce::SaveGuestContext(GuestContext* guest_ctx, void* raw_context) {
#ifdef __OHOS__
    if (auto* slot = NCE::ActiveSlot()) {
        slot->guest.store(nullptr, std::memory_order_release);
    }
#endif
    auto& host_ctx = static_cast<ucontext_t*>(raw_context)->uc_mcontext;

    auto* fpctx = GetFloatingPointState(host_ctx);

#ifdef __OHOS__
    if (False(static_cast<HaltReason>(guest_ctx->esr_el1.load()) & HaltReason::CodeGenerationFailure) ||
        (guest_ctx->parent && guest_ctx->parent->m_fault_signal.load(std::memory_order_relaxed))) {
#endif
    std::memcpy(guest_ctx->cpu_registers.data(), host_ctx.regs, sizeof(host_ctx.regs));
    std::memcpy(guest_ctx->vector_registers.data(), fpctx->vregs, sizeof(fpctx->vregs));
    guest_ctx->fpsr = fpctx->fpsr;
    guest_ctx->fpcr = fpctx->fpcr;
#ifdef __OHOS__
    guest_ctx->nzcv = static_cast<u32>(host_ctx.pstate & GuestConditionFlags);
    guest_ctx->pstate = guest_ctx->nzcv;
#else
    guest_ctx->pstate = static_cast<u32>(host_ctx.pstate);
#endif
    guest_ctx->pc = host_ctx.pc;
#ifdef __OHOS__
    if (host_ctx.pc >= reinterpret_cast<u64>(&EglantineNceLookupStart) &&
        host_ctx.pc < reinterpret_cast<u64>(&EglantineNceLookupEnd)) {
        guest_ctx->pc = reinterpret_cast<u64>(&EglantineNceLookupStart);
    }
#endif
    guest_ctx->sp = host_ctx.sp;
#ifdef __OHOS__
    }
#endif

    host_ctx.sp = guest_ctx->host_ctx.host_sp;

    std::memcpy(&host_ctx.regs[19], guest_ctx->host_ctx.host_saved_regs.data(),
                sizeof(guest_ctx->host_ctx.host_saved_regs));
    std::memcpy(&fpctx->vregs[8], guest_ctx->host_ctx.host_saved_vregs.data(),
                sizeof(guest_ctx->host_ctx.host_saved_vregs));

    host_ctx.pc = guest_ctx->host_ctx.host_saved_regs[11];

    host_ctx.regs[0] = guest_ctx->esr_el1.exchange(0);
}

bool ArmNce::HandleFailedGuestFault(GuestContext* guest_ctx, void* raw_info, void* raw_context) {
    auto& host_ctx = static_cast<ucontext_t*>(raw_context)->uc_mcontext;
    auto* info = static_cast<siginfo_t*>(raw_info);

    const bool is_prefetch_abort = host_ctx.pc == reinterpret_cast<u64>(info->si_addr);

#ifdef __OHOS__
    const auto signal = info->si_signo;
    const auto address = reinterpret_cast<u64>(info->si_addr);
    const bool data_fault = signal == GuestAccessFaultSignal ||
                            (signal == GuestAlignmentFaultSignal && info->si_code == BUS_ADRALN);
    const auto reason = !data_fault ? HaltReason::CodeGenerationFailure
                        : is_prefetch_abort ? HaltReason::PrefetchAbort : HaltReason::DataAbort;
    guest_ctx->parent->m_fault_signal.store(signal, std::memory_order_relaxed);
    guest_ctx->parent->m_fault_code.store(info->si_code, std::memory_order_relaxed);
    guest_ctx->parent->m_fault_address.store(address, std::memory_order_relaxed);
    guest_ctx->esr_el1.fetch_or(static_cast<u64>(reason));
#else
    if (!is_prefetch_abort) {
        host_ctx.pc += 4;
        return true;
    }

    guest_ctx->esr_el1.fetch_or(static_cast<u64>(HaltReason::PrefetchAbort));
#endif

    auto& thread_params = guest_ctx->parent->m_running_thread->GetNativeExecutionParameters();
    thread_params.lock.store(SpinLockLocked);

    SaveGuestContext(guest_ctx, raw_context);
    return false;
}

bool ArmNce::HandleGuestAlignmentFault(GuestContext* guest_ctx, void* raw_info, void* raw_context) {
#ifdef __OHOS__
    if (static_cast<siginfo_t*>(raw_info)->si_code <= 0) {
        HandleHostAlignmentFault(GuestAlignmentFaultSignal, raw_info, raw_context);
        return true;
    }
#else
    auto& host_ctx = static_cast<ucontext_t*>(raw_context)->uc_mcontext;
    auto* fpctx = GetFloatingPointState(host_ctx);
    auto& memory = guest_ctx->parent->m_running_thread->GetOwnerProcess()->GetMemory();

    auto next_pc = MatchAndExecuteOneInstruction(memory, &host_ctx, fpctx);
    if (next_pc) {
        host_ctx.pc = *next_pc;
        return true;
    }
#endif

    return HandleFailedGuestFault(guest_ctx, raw_info, raw_context);
}

bool ArmNce::HandleGuestAccessFault(GuestContext* guest_ctx, void* raw_info, void* raw_context) {
    auto* info = static_cast<siginfo_t*>(raw_info);
#ifdef __OHOS__
    if (info->si_code <= 0) {
        HandleHostAccessFault(GuestAccessFaultSignal, raw_info, raw_context);
        return true;
    }
    return HandleFailedGuestFault(guest_ctx, raw_info, raw_context);
#else
    const Common::ProcessAddress addr =
        (reinterpret_cast<u64>(info->si_addr) & ~Memory::YUZU_PAGEMASK);
    auto& memory = guest_ctx->parent->m_running_thread->GetOwnerProcess()->GetMemory();
    if (memory.InvalidateNCE(addr, Memory::YUZU_PAGESIZE)) {
        return true;
    }

    return HandleFailedGuestFault(guest_ctx, raw_info, raw_context);
#endif
}

bool ArmNce::HandleGuestIllegalInstruction(GuestContext* guest_ctx, void* raw_info,
                                           void* raw_context) {
#ifdef __OHOS__
    if (static_cast<siginfo_t*>(raw_info)->si_code <= 0) {
        HandleHostIllegalInstruction(GuestIllegalInstructionSignal, raw_info, raw_context);
        return true;
    }
#else
    if (Settings::GetDebugKnobAt(2)) {
        static_cast<ucontext_t*>(raw_context)->uc_mcontext.pc += 4;
        return true;
    }
#endif

    return HandleFailedGuestFault(guest_ctx, raw_info, raw_context);
}

void ArmNce::HandleHostAlignmentFault(int sig, void* raw_info, void* raw_context) {
#ifdef __OHOS__
    NCE::SignalThread::Forward(sig, static_cast<siginfo_t*>(raw_info), raw_context);
#else
    return g_orig_bus_action.sa_sigaction(sig, static_cast<siginfo_t*>(raw_info), raw_context);
#endif
}

void ArmNce::HandleHostAccessFault(int sig, void* raw_info, void* raw_context) {
#ifdef __OHOS__
    NCE::SignalThread::Forward(sig, static_cast<siginfo_t*>(raw_info), raw_context);
#else
    return g_orig_segv_action.sa_sigaction(sig, static_cast<siginfo_t*>(raw_info), raw_context);
#endif
}

void ArmNce::HandleHostIllegalInstruction(int sig, void* raw_info, void* raw_context) {
#ifdef __OHOS__
    NCE::SignalThread::Forward(sig, static_cast<siginfo_t*>(raw_info), raw_context);
#else
    auto* const info = static_cast<siginfo_t*>(raw_info);
    if (g_orig_ill_action.sa_flags & SA_SIGINFO) {
        return g_orig_ill_action.sa_sigaction(sig, info, raw_context);
    }

    const bool sent = info->si_code <= 0;
    if (g_orig_ill_action.sa_handler == SIG_IGN) {
        if (sent) {
            return;
        }
        Common::SigAction(sig, &g_orig_ill_action, nullptr);
        return;
    }
    if (g_orig_ill_action.sa_handler == SIG_DFL) {
        Common::SigAction(sig, &g_orig_ill_action, nullptr);
        if (sent) {
            raise(sig);
        }
        return;
    }
    g_orig_ill_action.sa_handler(sig);
#endif
}

void ArmNce::LockThread(Kernel::KThread* thread) {
    auto* thread_params = &thread->GetNativeExecutionParameters();
    LockThreadParameters(thread_params);
}

void ArmNce::UnlockThread(Kernel::KThread* thread) {
    auto* thread_params = &thread->GetNativeExecutionParameters();
#ifndef __OHOS__
    m_guest_ctx.tpidr_el0 = thread_params->tpidr_el0;
    m_guest_ctx.tpidrro_el0 = thread_params->tpidrro_el0;
#endif
    thread_params->native_context = nullptr;
    UnlockThreadParameters(thread_params);
}

HaltReason ArmNce::RunThread(Kernel::KThread* thread) {
#ifdef __OHOS__
    if (m_thread_id < 0) {
        return HaltReason::CodeGenerationFailure;
    }
#endif
    HaltReason hr = static_cast<HaltReason>(m_guest_ctx.esr_el1.exchange(0));
    if (True(hr)) {
        return hr;
    }

    auto* thread_params = &thread->GetNativeExecutionParameters();
    auto* process = thread->GetOwnerProcess();

    const u64 tpidr_el0_cache = m_guest_ctx.tpidr_el0;
    const u64 tpidrro_el0_cache = m_guest_ctx.tpidrro_el0;

    m_running_thread = thread;
    m_guest_ctx.parent = this;
    thread_params->native_context = &m_guest_ctx;
    thread_params->tpidr_el0 = tpidr_el0_cache;
    thread_params->tpidrro_el0 = tpidrro_el0_cache;

#ifdef __OHOS__
    m_fault_signal.store(0, std::memory_order_relaxed);
    m_guest_ctx.interrupt_queued.store(false, std::memory_order_relaxed);
    __atomic_store_n(&thread_params->is_running, true, __ATOMIC_RELEASE);
#else
    std::atomic_thread_fence(std::memory_order_release);
    thread_params->is_running = true;
#endif

    const auto& post_handlers = process->GetPostHandlers();
#ifdef __OHOS__
    const NCE::ScopedHostFp host_fp;
#endif
    const auto it = post_handlers.find(m_guest_ctx.pc);
    if (it != post_handlers.end()) {
#ifdef __OHOS__
        signal_thread.SetActive(thread_params);
#endif
        hr = ReturnToRunCodeByTrampoline(thread_params, &m_guest_ctx, it->second);
    } else {
#ifdef __OHOS__
        NCE::entering_guest.store(thread_params, std::memory_order_relaxed);
#endif
        hr = ReturnToRunCodeByExceptionLevelChange(m_thread_id, thread_params);
#ifdef __OHOS__
        NCE::entering_guest.store(nullptr, std::memory_order_relaxed);
#endif
    }
#ifdef __OHOS__
    signal_thread.SetActive(nullptr);
    __atomic_store_n(&thread_params->is_running, false, __ATOMIC_RELEASE);
#else
    thread_params->is_running = false;
#endif

    std::atomic_thread_fence(std::memory_order_acquire);

    const u64 final_tpidr_el0 = thread_params->tpidr_el0;

    thread_params->native_context = nullptr;
    m_running_thread = nullptr;

    m_guest_ctx.tpidr_el0 = final_tpidr_el0;
#ifdef __OHOS__
    m_guest_ctx.pstate = m_guest_ctx.nzcv;
    if (True(hr & (HaltReason::CodeGenerationFailure | HaltReason::PrefetchAbort))) {
        const auto signal = m_fault_signal.load(std::memory_order_relaxed);
        const auto entry = GetInteger(process->GetEntryPoint());
        LOG_ERROR(Core_ARM,
                  "OHOS NCE fault: CPU {}, thread {}, path {}, signal {}, code {}, address {:#x}, "
                  "PC +{:#x}, LR +{:#x}",
                  m_core_index, thread->GetThreadId(), it != post_handlers.end() ? "svc" : "entry",
                  signal, signal ? m_fault_code.load(std::memory_order_relaxed) : 0,
                  signal ? m_fault_address.load(std::memory_order_relaxed) : 0,
                  m_guest_ctx.pc - entry, m_guest_ctx.cpu_registers[30] - entry);
    }
    static const bool trace = [] {
        const auto* value = std::getenv("EDEN_NX2_TIMELINE");
        return value && value[0] == '1';
    }();
    if (trace) {
        static thread_local std::chrono::steady_clock::time_point next{};
        static thread_local u64 slices{}, interrupts{}, faults{};
        ++slices;
        interrupts += True(hr & HaltReason::BreakLoop);
        faults += True(hr & HaltReason::DataAbort);
        const auto now = std::chrono::steady_clock::now();
        if (now >= next) {
            std::fprintf(stderr, "NCE cpu=%zu slices=%llu interrupts=%llu faults=%llu last_svc=%x pc_offset=%llx lr_offset=%llx\n",
                         m_core_index, static_cast<unsigned long long>(slices),
                         static_cast<unsigned long long>(interrupts), static_cast<unsigned long long>(faults),
                         m_guest_ctx.svc, static_cast<unsigned long long>(m_guest_ctx.pc - GetInteger(process->GetEntryPoint())),
                         static_cast<unsigned long long>(m_guest_ctx.cpu_registers[30] - GetInteger(process->GetEntryPoint())));
            next = now + std::chrono::seconds{1};
            slices = interrupts = faults = 0;
        }
    }
    if (False(hr & HaltReason::DataAbort) && (False(hr & HaltReason::BreakLoop) ||
                                             m_guest_ctx.pc != m_retry_pc)) {
        m_retry_count = 0;
    }
#endif

    return hr;
}

HaltReason ArmNce::StepThread(Kernel::KThread* thread) {
    return HaltReason::StepThread;
}

u32 ArmNce::GetSvcNumber() const {
    return m_guest_ctx.svc;
}

void ArmNce::GetSvcArguments(std::span<uint64_t, 8> args) const {
    for (size_t i = 0; i < 8; i++) {
        args[i] = m_guest_ctx.cpu_registers[i];
    }
}

void ArmNce::SetSvcArguments(std::span<const uint64_t, 8> args) {
    for (size_t i = 0; i < 8; i++) {
        m_guest_ctx.cpu_registers[i] = args[i];
    }
}

ArmNce::ArmNce(System& system, bool uses_wall_clock, std::size_t core_index)
    : ArmInterface{uses_wall_clock}, m_system{system}, m_core_index{core_index} {
    m_guest_ctx.system = &m_system;
}

ArmNce::~ArmNce() = default;

#ifdef __OHOS__
bool ArmNce::ResolveDataFault(Kernel::KThread& thread) {
    auto& process = *thread.GetOwnerProcess();
    const auto address = m_fault_address.load(std::memory_order_relaxed);
    const auto signal = m_fault_signal.load(std::memory_order_relaxed);
    auto& memory = process.GetMemory();
    const auto& table = std::as_const(process.GetPageTable());
    const auto& pages = table.GetImpl().entries;
    const auto page = address >> Memory::YUZU_PAGEBITS;
    if (m_retry_thread != thread.GetThreadId() || m_retry_pc != m_guest_ctx.pc ||
        m_retry_address != address) {
        m_retry_count = 0;
        m_retry_thread = thread.GetThreadId();
        m_retry_address = address;
        m_retry_pc = m_guest_ctx.pc;
    }
    const auto permission = [&](u64 addr) {
        Kernel::KMemoryInfo info{};
        Kernel::Svc::PageInfo page_info{};
        return memory.IsValidVirtualAddress(addr) &&
                       table.QueryInfo(&info, &page_info, addr).IsSuccess()
                   ? info.GetPermission()
                   : Kernel::KMemoryPermission::None;
    };
    const auto perm = permission(address);
    const bool writable = perm == Kernel::KMemoryPermission::UserReadWrite;
    const bool valid = (writable || perm == Kernel::KMemoryPermission::UserRead) &&
                       !m_system.DeviceMemory().buffer.MappingFailed();
    if (signal == GuestAccessFaultSignal && valid && writable && m_retry_count < 3 &&
        memory.InvalidateNCE(address & ~Memory::YUZU_PAGEMASK, Memory::YUZU_PAGESIZE)) {
        ++m_retry_count;
        return true;
    }
    const auto type = page < pages.size() ? pages[page].Type() : Common::PageType::Unmapped;
    const bool tracked = type == Common::PageType::RasterizerCachedMemory;
    const bool ordinary = type == Common::PageType::Memory;
    if (signal == GuestAccessFaultSignal && valid && writable && ordinary && m_retry_count == 0) {
        ++m_retry_count;
        return true;
    }
    if (valid && (tracked || ordinary) && (m_guest_ctx.pc & 3) == 0 &&
        permission(m_guest_ctx.pc) == Kernel::KMemoryPermission::UserReadExecute) {
        mcontext_t ctx{};
        fpsimd_context fp{};
        ctx.sp = m_guest_ctx.sp;
        ctx.pc = m_guest_ctx.pc;
        std::memcpy(ctx.regs, m_guest_ctx.cpu_registers.data(), sizeof(ctx.regs));
        std::memcpy(fp.vregs, m_guest_ctx.vector_registers.data(), sizeof(fp.vregs));
        const auto next = MatchAndExecuteOneInstruction(memory, &ctx, &fp, {&process, address});
        if (next) {
            m_guest_ctx.sp = ctx.sp;
            m_guest_ctx.pc = *next;
            std::memcpy(m_guest_ctx.cpu_registers.data(), ctx.regs, sizeof(ctx.regs));
            std::memcpy(m_guest_ctx.vector_registers.data(), fp.vregs, sizeof(fp.vregs));
            m_retry_count = 0;
            return true;
        }
    }
    LOG_ERROR(Core_ARM, "NCE unmapped or protected data at {:#x} (PC +{:#x}, LR +{:#x}, tracked {}, "
                        "valid {}, signal {}, code {}, permission {:#x}, retries {}, thread {})",
              address, m_guest_ctx.pc - GetInteger(process.GetEntryPoint()),
              m_guest_ctx.cpu_registers[30] - GetInteger(process.GetEntryPoint()), tracked, valid,
              signal, m_fault_code.load(std::memory_order_relaxed), static_cast<u32>(perm),
              m_retry_count, thread.GetThreadId());
    return false;
}

bool ArmNce::SupportsSignals() {
    return NCE::SignalThread::Available();
}

void ArmNce::Initialize() {
    using Handler = decltype(sigaction::sa_sigaction);
    static thread_local const pid_t tid = gettid();
    if (m_thread_id != tid) {
        const bool attached = signal_thread.Attach({
            reinterpret_cast<Handler>(&ArmNce::ReturnToRunCodeByExceptionLevelChangeSignalHandler),
            reinterpret_cast<Handler>(&ArmNce::BreakFromRunCodeSignalHandler),
            reinterpret_cast<Handler>(&ArmNce::GuestAlignmentFaultSignalHandler),
            reinterpret_cast<Handler>(&ArmNce::GuestAccessFaultSignalHandler),
            reinterpret_cast<Handler>(&ArmNce::GuestIllegalInstructionSignalHandler),
        });
        if (!attached) {
            m_thread_id = -1;
            LOG_ERROR(Core_ARM, "NCE cannot register the CPU thread's signal stack and handlers");
            return;
        }
        m_thread_id = tid;
        const auto& arena = m_system.DeviceMemory().buffer;
        m_guest_ctx.guest_begin = reinterpret_cast<u64>(arena.VirtualBasePointer());
        m_guest_ctx.guest_end = arena.VirtualSize();
    }
}
#else
void ArmNce::Initialize() {
    if (m_thread_id == -1) {
        m_thread_id = gettid();
    }

    if (!m_stack) {
        m_stack = std::make_unique<u8[]>(StackSize);

        stack_t ss{};
        ss.ss_sp = m_stack.get();
        ss.ss_size = StackSize;
        sigaltstack(&ss, nullptr);
    }

    static std::once_flag flag;
    std::call_once(flag, [] {
        using HandlerType = decltype(sigaction::sa_sigaction);

        sigset_t signal_mask;
        sigemptyset(&signal_mask);
        sigaddset(&signal_mask, ReturnToRunCodeByExceptionLevelChangeSignal);
        sigaddset(&signal_mask, BreakFromRunCodeSignal);
        sigaddset(&signal_mask, GuestAlignmentFaultSignal);
        sigaddset(&signal_mask, GuestAccessFaultSignal);
        sigaddset(&signal_mask, GuestIllegalInstructionSignal);

        struct sigaction return_to_run_code_action {};
        return_to_run_code_action.sa_flags = SA_SIGINFO | SA_ONSTACK;
        return_to_run_code_action.sa_sigaction = reinterpret_cast<HandlerType>(
            &ArmNce::ReturnToRunCodeByExceptionLevelChangeSignalHandler);
        return_to_run_code_action.sa_mask = signal_mask;
        Common::SigAction(ReturnToRunCodeByExceptionLevelChangeSignal, &return_to_run_code_action,
                          nullptr);

        struct sigaction break_from_run_code_action {};
        break_from_run_code_action.sa_flags = SA_SIGINFO | SA_ONSTACK;
        break_from_run_code_action.sa_sigaction =
            reinterpret_cast<HandlerType>(&ArmNce::BreakFromRunCodeSignalHandler);
        break_from_run_code_action.sa_mask = signal_mask;
        Common::SigAction(BreakFromRunCodeSignal, &break_from_run_code_action, nullptr);

        struct sigaction alignment_fault_action {};
        alignment_fault_action.sa_flags = SA_SIGINFO | SA_ONSTACK;
        alignment_fault_action.sa_sigaction =
            reinterpret_cast<HandlerType>(&ArmNce::GuestAlignmentFaultSignalHandler);
        alignment_fault_action.sa_mask = signal_mask;
        Common::SigAction(GuestAlignmentFaultSignal, &alignment_fault_action, nullptr);

        struct sigaction access_fault_action {};
        access_fault_action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
        access_fault_action.sa_sigaction =
            reinterpret_cast<HandlerType>(&ArmNce::GuestAccessFaultSignalHandler);
        access_fault_action.sa_mask = signal_mask;
        Common::SigAction(GuestAccessFaultSignal, &access_fault_action, &g_orig_segv_action);

        struct sigaction illegal_instruction_action {};
        illegal_instruction_action.sa_flags = SA_SIGINFO | SA_ONSTACK;
        illegal_instruction_action.sa_sigaction =
            reinterpret_cast<HandlerType>(&ArmNce::GuestIllegalInstructionSignalHandler);
        illegal_instruction_action.sa_mask = signal_mask;
        Common::SigAction(GuestIllegalInstructionSignal, &illegal_instruction_action,
                          &g_orig_ill_action);
    });
}
#endif

void ArmNce::SetTpidrroEl0(u64 value) {
    m_guest_ctx.tpidrro_el0 = value;
}

void ArmNce::GetContext(Kernel::Svc::ThreadContext& ctx) const {
    for (size_t i = 0; i < 29; i++) {
        ctx.r[i] = m_guest_ctx.cpu_registers[i];
    }
    ctx.fp = m_guest_ctx.cpu_registers[29];
    ctx.lr = m_guest_ctx.cpu_registers[30];
    ctx.sp = m_guest_ctx.sp;
    ctx.pc = m_guest_ctx.pc;
    ctx.pstate = m_guest_ctx.pstate;
    ctx.v = m_guest_ctx.vector_registers;
    ctx.fpcr = m_guest_ctx.fpcr;
    ctx.fpsr = m_guest_ctx.fpsr;
    ctx.tpidr = m_guest_ctx.tpidr_el0;
}

void ArmNce::SetContext(const Kernel::Svc::ThreadContext& ctx) {
    for (size_t i = 0; i < 29; i++) {
        m_guest_ctx.cpu_registers[i] = ctx.r[i];
    }
    m_guest_ctx.cpu_registers[29] = ctx.fp;
    m_guest_ctx.cpu_registers[30] = ctx.lr;
    m_guest_ctx.sp = ctx.sp;
    m_guest_ctx.pc = ctx.pc;
    m_guest_ctx.pstate = ctx.pstate;
#ifdef __OHOS__
    m_guest_ctx.nzcv = ctx.pstate & GuestConditionFlags;
#endif
    m_guest_ctx.vector_registers = ctx.v;
    m_guest_ctx.fpcr = ctx.fpcr;
    m_guest_ctx.fpsr = ctx.fpsr;
    m_guest_ctx.tpidr_el0 = ctx.tpidr;
}

void ArmNce::SignalInterrupt(Kernel::KThread* thread) {
    constexpr u64 break_loop = static_cast<u64>(HaltReason::BreakLoop);
    if ((m_guest_ctx.esr_el1.fetch_or(break_loop) & break_loop) != 0) return;

    auto* params = &thread->GetNativeExecutionParameters();
    LockThreadParameters(params);

    std::atomic_thread_fence(std::memory_order_acquire);

#ifdef __OHOS__
    if (__atomic_load_n(&params->is_running, __ATOMIC_ACQUIRE)) {
        m_guest_ctx.interrupt_queued.store(true, std::memory_order_release);
        if (syscall(SYS_tgkill, getpid(), m_thread_id, BreakFromRunCodeSignal) != 0) {
            LOG_ERROR(Core_ARM, "OHOS NCE interrupt delivery failed on CPU {}: {}", m_core_index,
                      errno);
            m_guest_ctx.interrupt_queued.store(false, std::memory_order_relaxed);
            m_guest_ctx.esr_el1.fetch_or(static_cast<u64>(HaltReason::CodeGenerationFailure));
            UnlockThreadParameters(params);
        }
#else
    if (params->is_running) {
        syscall(SYS_tkill, m_thread_id, BreakFromRunCodeSignal);
#endif
    } else {
        UnlockThreadParameters(params);
    }
}

[[maybe_unused]] const std::size_t CACHE_PAGE_SIZE = 4096;

void ArmNce::ClearInstructionCache() {
#ifdef __aarch64__
    asm volatile("dsb ish\n"
                 "dsb ish\n"
                 "isb" ::: "memory");
#endif
}

void ArmNce::InvalidateCacheRange(u64 addr, std::size_t size) {
    this->ClearInstructionCache();
}

}
