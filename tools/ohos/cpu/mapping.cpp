// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <sys/mman.h>
#include <unistd.h>

namespace {

constexpr std::size_t Page = 4096;
constexpr std::size_t Alignment = 2ULL << 20;
constexpr std::size_t GiB = 1ULL << 30;
constexpr std::size_t Backing = 14 * GiB;
constexpr std::size_t Arena = 256 * GiB;
constexpr std::size_t Limit = 512 * GiB;
constexpr int Private = MAP_PRIVATE | MAP_ANONYMOUS;
constexpr int ReadWrite = PROT_READ | PROT_WRITE;
constexpr int ReadExecute = PROT_READ | PROT_EXEC;

void Check(bool ok, const char* operation) {
    if (!ok) {
        std::fprintf(stderr, "FAIL %s errno=%d\n", operation, errno);
        std::exit(EXIT_FAILURE);
    }
}

void TestPrivate() {
    void* page = mmap(nullptr, Page, ReadWrite, Private, -1, 0);
    Check(page != MAP_FAILED, "private page");
    const int rx = mprotect(page, Page, ReadExecute);
    std::printf("private_rw_to_rx_errno=%d\n", rx ? errno : 0);
    Check(munmap(page, Page) == 0, "free private page");
}

void TestAliases(int fd, char* backing, char* arena) {
    char* const last = arena + Arena - Page;
    constexpr off_t offset = Backing - Page;
    Check(mmap(arena, Page, ReadWrite, MAP_SHARED | MAP_FIXED, fd, offset) == arena,
          "map first alias");
    Check(mmap(last, Page, PROT_READ, MAP_SHARED | MAP_FIXED, fd, offset) == last,
          "map last alias");
    volatile char* const source = backing + offset;
    volatile char* const first_alias = arena;
    const volatile char* const last_alias = last;
    source[0] = 23;
    first_alias[Page - 1] = 42;
    Check(first_alias[0] == 23 && last_alias[0] == 23 && source[Page - 1] == 42 &&
              last_alias[Page - 1] == 42,
          "bidirectional sparse alias");
    Check(mprotect(arena, Page, PROT_NONE) == 0 && mprotect(arena, Page, PROT_READ) == 0 &&
              mprotect(arena, Page, ReadWrite) == 0,
          "shared protection");
    Check(mprotect(backing + offset, Page, PROT_READ) == 0 && mprotect(arena, Page, PROT_READ) == 0,
          "close all writable views");
    const int rx = mprotect(arena, Page, ReadExecute);
    std::printf("memfd_r_to_rx_errno=%d\n", rx ? errno : 0);
    Check(mmap(arena, Page, PROT_NONE, Private | MAP_FIXED, -1, 0) == arena, "restore first page");
    void* executable = mmap(nullptr, Page, ReadExecute, MAP_SHARED, fd, offset);
    std::printf("memfd_map_rx_errno=%d\n", executable == MAP_FAILED ? errno : 0);
    if (executable != MAP_FAILED) {
        Check(munmap(executable, Page) == 0, "free read-execute page");
    }
    Check(mprotect(arena, Page, ReadWrite) == 0, "private remap writable");
    first_alias[0] = 19;
    Check(first_alias[0] == 19 && last_alias[0] == 23, "remap isolated");
}

}

int main() {
    Check(sysconf(_SC_PAGESIZE) == Page, "4 KiB pages");
    TestPrivate();
    const int fd = memfd_create("EglantineMapping", MFD_CLOEXEC);
    Check(fd >= 0, "memfd_create");
    Check(ftruncate(fd, Backing) == 0, "14 GiB sparse file");
    auto* const backing = static_cast<char*>(mmap(nullptr, Backing, ReadWrite, MAP_SHARED, fd, 0));
    Check(backing != MAP_FAILED, "14 GiB backing");
    void* large = mmap(nullptr, Limit, PROT_NONE, Private | MAP_NORESERVE, -1, 0);
    std::printf("reserve_39bit_errno=%d\n", large == MAP_FAILED ? errno : 0);
    if (large != MAP_FAILED) {
        Check(munmap(large, Limit) == 0, "release 39-bit window");
    }
    constexpr std::size_t size = Arena + Alignment;
    void* const hint = reinterpret_cast<void*>(64 * GiB - Page);
    void* const base = mmap(hint, size, PROT_NONE, Private | MAP_NORESERVE, -1, 0);
    Check(base != MAP_FAILED, "256 GiB reservation");
    const auto start = reinterpret_cast<std::uintptr_t>(base);
    Check(start > 0 && start <= Limit - size, "39-bit extent");
    const auto aligned = (start + Alignment - 1) & ~(Alignment - 1);
    Check(aligned >= start + Page && aligned + Arena + Page <= start + size, "guard pages");
    std::printf("hint_matched=%d aligned_base_gib=%.3f\n", base == hint,
                static_cast<double>(aligned) / GiB);
    TestAliases(fd, backing, reinterpret_cast<char*>(aligned));
    Check(munmap(base, size) == 0, "release arena");
    Check(munmap(backing, Backing) == 0 && close(fd) == 0, "release backing");
    std::puts("PASS 14 GiB backing, 256 GiB aligned arena, aliases, protection and remap");
}
