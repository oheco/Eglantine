// SPDX-License-Identifier: GPL-3.0-or-later

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

#ifndef __AARCH64EL__
#error This probe requires little-endian AArch64.
#endif

namespace {

constexpr std::size_t Page = 4096;
constexpr std::size_t SignalStackSize = 128 * 1024;
constexpr int ReadWrite = PROT_READ | PROT_WRITE;
constexpr int Private = MAP_PRIVATE | MAP_ANONYMOUS;

void Require(bool success, const char* check) {
    if (!success) {
        std::fprintf(stderr, "FAIL %s\n", check);
        std::exit(EXIT_FAILURE);
    }
}

void CheckCall(int result, const char* operation) {
    if (result != 0) {
        const int error = result == -1 ? errno : result;
        std::fprintf(stderr, "FAIL %s: %s (%d)\n", operation, std::strerror(error), error);
        std::exit(EXIT_FAILURE);
    }
}

char* Map(std::size_t size, int prot, int flags, int fd = -1, off_t offset = 0,
          char* address = nullptr) {
    void* mapping = mmap(address, size, prot, flags, fd, offset);
    if (mapping == MAP_FAILED) {
        CheckCall(-1, "mmap");
    }
    return static_cast<char*>(mapping);
}

void TestMemory() {
    char* window = Map(Page, ReadWrite, Private);
    volatile char* view = window;
    view[0] = 7;
    view[Page - 1] = 9;
    CheckCall(mprotect(window, Page, PROT_READ), "mprotect(R)");
    Require(view[0] == 7 && view[Page - 1] == 9, "private page readback");
    std::puts("PASS private mmap RW -> R");

    const int fd = memfd_create("EglantineProbe", MFD_CLOEXEC);
    if (fd < 0) {
        CheckCall(-1, "memfd_create");
    }
    CheckCall(ftruncate(fd, 2 * Page), "ftruncate");
    char* backing = Map(2 * Page, ReadWrite, MAP_SHARED, fd);
    volatile char* bytes = backing;
    bytes[0] = 3;
    bytes[Page] = 13;
    Require(Map(Page, ReadWrite, MAP_SHARED | MAP_FIXED, fd, Page, window) == window,
            "map backing page into reserved window");
    CheckCall(close(fd), "close memfd");
    Require(view[0] == 13, "initial window read");
    bytes[Page] = 15;
    Require(view[0] == 15, "backing -> window");
    view[Page - 1] = 27;
    Require(bytes[2 * Page - 1] == 27 && bytes[0] == 3, "window -> backing at offset 4096");
    Require(Map(Page, PROT_NONE, Private | MAP_FIXED, -1, 0, window) == window,
            "restore reserved window");
    CheckCall(mprotect(window, Page, ReadWrite), "mprotect(RW)");
    view[0] = 42;
    Require(bytes[Page] == 15 && view[0] == 42, "separate window after unmap");
    CheckCall(munmap(window, Page), "munmap window");
    CheckCall(munmap(backing, 2 * Page), "munmap backing");
    std::puts("PASS memfd MAP_SHARED offset=4096 bidirectional alias and private remap");
}

void TestCodeCache() {
    constexpr std::uint32_t AddW0Immediate = 0x11000000;
    constexpr std::uint32_t Return = 0xd65f03c0;
    char* page = Map(Page, ReadWrite, Private);
    const auto run = [page](std::uint32_t addend) {
        const std::uint32_t code[]{AddW0Immediate | (addend << 10), Return};
        std::memcpy(page, code, sizeof(code));
        __builtin___clear_cache(page, page + sizeof(code));
        CheckCall(mprotect(page, Page, PROT_READ | PROT_EXEC), "mprotect(RX)");
        return reinterpret_cast<int (*)(int)>(page)(5);
    };
    const int first = run(37);
    Require(first == 42, "first add");
    CheckCall(mprotect(page, Page, ReadWrite), "mprotect(RW) for rewrite");
    const int second = run(94);
    Require(second == 99, "rewritten add");
    CheckCall(munmap(page, Page), "munmap code cache");
    std::printf("PASS AArch64 JIT RW -> RX -> RW -> RX results=%d,%d\n", first, second);
}

thread_local volatile int tls_value = 0;
static_assert(std::atomic<std::uintptr_t>::is_always_lock_free);
std::atomic<std::uintptr_t> signal_local{0};
volatile sig_atomic_t reported_stack_size = 0;
volatile sig_atomic_t has_context = 0;
volatile sig_atomic_t has_fpsimd = 0;

bool ContainsFpSimd(const mcontext_t& context) {
    const auto* bytes = reinterpret_cast<const unsigned char*>(&context.__reserved);
    std::size_t remaining = sizeof(context.__reserved);
    while (remaining >= sizeof(_aarch64_ctx)) {
        _aarch64_ctx header;
        __builtin_memcpy(&header, bytes, sizeof(header));
        if (header.size < sizeof(header) || header.size > remaining) {
            return false;
        }
        if (header.magic == FPSIMD_MAGIC) {
            return header.size >= sizeof(fpsimd_context);
        }
        bytes += header.size;
        remaining -= header.size;
    }
    return false;
}

void InspectSignal(int number, siginfo_t* info, void* raw) {
    if (number != SIGUSR1 || !info || info->si_signo != number || !raw) {
        return;
    }
    const auto& context = *static_cast<const ucontext_t*>(raw);
    signal_local.store(reinterpret_cast<std::uintptr_t>(&number), std::memory_order_relaxed);
    reported_stack_size = static_cast<sig_atomic_t>(context.uc_stack.ss_size);
    has_context = context.uc_mcontext.pc != 0 && context.uc_mcontext.sp != 0;
    has_fpsimd = ContainsFpSimd(context.uc_mcontext);
}

void* TestWorker(void*) {
    Require(tls_value == 0, "initial worker TLS");
    tls_value = 23;
    stack_t stack{};
    stack.ss_sp = Map(SignalStackSize, ReadWrite, Private);
    stack.ss_size = SignalStackSize;
    stack_t previous_stack{};
    CheckCall(sigaltstack(&stack, &previous_stack), "sigaltstack");

    struct sigaction action {};
    struct sigaction previous_action {};
    action.sa_sigaction = InspectSignal;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    CheckCall(sigemptyset(&action.sa_mask), "sigemptyset");
    CheckCall(sigaddset(&action.sa_mask, SIGUSR1), "sigaddset");
    CheckCall(sigaction(SIGUSR1, &action, &previous_action), "sigaction");
    sigset_t previous_mask{};
    CheckCall(pthread_sigmask(SIG_UNBLOCK, &action.sa_mask, &previous_mask), "unblock SIGUSR1");
    CheckCall(raise(SIGUSR1), "raise SIGUSR1");
    CheckCall(pthread_sigmask(SIG_SETMASK, &previous_mask, nullptr), "restore signal mask");
    CheckCall(sigaction(SIGUSR1, &previous_action, nullptr), "restore sigaction");
    CheckCall(sigaltstack(&previous_stack, nullptr), "restore sigaltstack");
    const auto base = reinterpret_cast<std::uintptr_t>(stack.ss_sp);
    const auto local = signal_local.load(std::memory_order_relaxed);
    CheckCall(munmap(stack.ss_sp, SignalStackSize), "munmap signal stack");
    Require(local != 0, "SIGUSR1 delivery with SA_SIGINFO");
    Require(local - base < SignalStackSize, "SIGUSR1 delivery on alternate stack");
    Require(tls_value == 23, "worker TLS after signal");
    return nullptr;
}

void TestThread() {
    tls_value = 17;
    pthread_t worker;
    CheckCall(pthread_create(&worker, nullptr, TestWorker, nullptr), "pthread_create");
    CheckCall(pthread_join(worker, nullptr), "pthread_join");
    Require(tls_value == 17, "main TLS after join");
    std::puts("PASS pthread TLS isolation");
    Require(has_context, "ucontext PC/SP");
    Require(has_fpsimd, "AArch64 FPSIMD context");
    std::printf("PASS SIGUSR1 sigaction sigaltstack=128KiB ucontext PC/SP FPSIMD "
                "(uc_stack.ss_size=%d)\n",
                reported_stack_size);
}

}

int main() {
    const long page_size = sysconf(_SC_PAGESIZE);
    std::printf("AArch64 page_size=%ld\n", page_size);
    Require(page_size == Page, "4096-byte host page");
    TestMemory();
    TestCodeCache();
    TestThread();
    return EXIT_SUCCESS;
}
