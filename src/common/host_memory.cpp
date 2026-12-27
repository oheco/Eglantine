// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#ifdef _WIN32

#include <iterator>
#include "common/container/unordered_map.h"
#include <boost/icl/separate_interval_set.hpp>
#include <windows.h>
#include "common/dynamic_library.h"

#else

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <boost/icl/interval_set.hpp>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include "common/scope_exit.h"

#if defined(__OHOS__)
#include <boost/icl/interval_map.hpp>
#include <linux/fs.h>
#endif
#if defined(__linux__)
#include <sys/random.h>
#elif defined(__APPLE__)
#include <sys/types.h>
#include <sys/random.h>
#include <mach/vm_map.h>
#include <mach/mach.h>
#elif defined(__FreeBSD__)
#include <sys/shm.h>
#elif defined(__OPENORBIS__)
#include <orbis/libkernel.h>
#endif

#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif
#ifndef MAP_ALIGNED_SUPER
#define MAP_ALIGNED_SUPER 0
#endif
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif

#endif

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <map>
#include <mutex>
#include <utility>
#include <random>
#include <utility>
#include <thread>
#include <string_view>
#include <string>
#include <cerrno>
#include <cstring>
#include <cstdio>
#include <chrono>

#include "common/alignment.h"
#include "common/assert.h"
#include "common/div_ceil.h"
#include "common/free_region_manager.h"
#include "common/host_memory.h"
#include "common/logging.h"
#include "common/settings.h"

#if defined(__ANDROID__) && __ANDROID_API__ < 30
#include <sys/syscall.h>
#ifndef MFD_CLOEXEC
#define MFD_CLOEXEC 0x0001U
#endif
static int memfd_create(const char* name, unsigned int flags) {
    return syscall(__NR_memfd_create, name, flags);
}
#endif

namespace Common {

[[maybe_unused]] constexpr size_t PageAlignment = 0x1000;
[[maybe_unused]] constexpr size_t HugePageSize = 0x200000;

#ifdef _WIN32

#ifndef MEM_RESERVE_PLACEHOLDER
#define MEM_RESERVE_PLACEHOLDER 0x00040000
#endif
#ifndef MEM_REPLACE_PLACEHOLDER
#define MEM_REPLACE_PLACEHOLDER 0x00004000
#endif
#ifndef MEM_COALESCE_PLACEHOLDERS
#define MEM_COALESCE_PLACEHOLDERS 0x00000001
#endif
#ifndef MEM_PRESERVE_PLACEHOLDER
#define MEM_PRESERVE_PLACEHOLDER 0x00000002
#endif

using PFN_CreateFileMapping2 = _Ret_maybenull_ HANDLE(WINAPI*)(
    _In_ HANDLE File, _In_opt_ SECURITY_ATTRIBUTES* SecurityAttributes, _In_ ULONG DesiredAccess,
    _In_ ULONG PageProtection, _In_ ULONG AllocationAttributes, _In_ ULONG64 MaximumSize,
    _In_opt_ PCWSTR Name,
    _Inout_updates_opt_(ParameterCount) MEM_EXTENDED_PARAMETER* ExtendedParameters,
    _In_ ULONG ParameterCount);

using PFN_VirtualAlloc2 = _Ret_maybenull_ PVOID(WINAPI*)(
    _In_opt_ HANDLE Process, _In_opt_ PVOID BaseAddress, _In_ SIZE_T Size,
    _In_ ULONG AllocationType, _In_ ULONG PageProtection,
    _Inout_updates_opt_(ParameterCount) MEM_EXTENDED_PARAMETER* ExtendedParameters,
    _In_ ULONG ParameterCount);

using PFN_MapViewOfFile3 = _Ret_maybenull_ PVOID(WINAPI*)(
    _In_ HANDLE FileMapping, _In_opt_ HANDLE Process, _In_opt_ PVOID BaseAddress,
    _In_ ULONG64 Offset, _In_ SIZE_T ViewSize, _In_ ULONG AllocationType, _In_ ULONG PageProtection,
    _Inout_updates_opt_(ParameterCount) MEM_EXTENDED_PARAMETER* ExtendedParameters,
    _In_ ULONG ParameterCount);

using PFN_UnmapViewOfFile2 = BOOL(WINAPI*)(_In_ HANDLE Process, _In_ PVOID BaseAddress,
                                           _In_ ULONG UnmapFlags);

template <typename T>
static void GetFuncAddress(Common::DynamicLibrary& dll, const char* name, T& pfn) {
    if (!dll.GetSymbol(name, &pfn)) {
        LOG_CRITICAL(HW_Memory, "Failed to load {}", name);
    }
}

template <typename F>
static void ForEachBackingView(size_t offset, size_t length, F&& fn) {
    const size_t end = offset + length;
    while (offset < end) {
        const size_t view_end =
            (offset / HostMemory::BackingViewSize + 1) * HostMemory::BackingViewSize;
        const size_t part_end = (std::min)(view_end, end);
        fn(offset, part_end - offset);
        offset = part_end;
    }
}

class HostMemory::Impl {
public:
    explicit Impl(size_t backing_size_, size_t virtual_size_)
        : backing_size{backing_size_}
        , virtual_size{virtual_size_}
        , process{GetCurrentProcess()}
        , kernelbase_dll("Kernelbase")
    {}

    bool Init() {
        if (!kernelbase_dll.IsOpen()) {
            LOG_CRITICAL(HW_Memory, "Failed to load Kernelbase.dll");
            return false;
        }
        GetFuncAddress(kernelbase_dll, "CreateFileMapping2", pfn_CreateFileMapping2);
        GetFuncAddress(kernelbase_dll, "VirtualAlloc2", pfn_VirtualAlloc2);
        GetFuncAddress(kernelbase_dll, "MapViewOfFile3", pfn_MapViewOfFile3);
        GetFuncAddress(kernelbase_dll, "UnmapViewOfFile2", pfn_UnmapViewOfFile2);

        if (!pfn_CreateFileMapping2 || !pfn_VirtualAlloc2 || !pfn_MapViewOfFile3 || !pfn_UnmapViewOfFile2) {
            LOG_CRITICAL(HW_Memory, "Failed to find functions for virtual allocs");
            return false;
        }

        backing_handle = pfn_CreateFileMapping2(INVALID_HANDLE_VALUE, nullptr, FILE_MAP_WRITE | FILE_MAP_READ, PAGE_READWRITE, SEC_COMMIT, backing_size, nullptr, nullptr, 0);
        if (!backing_handle) {
            LOG_CRITICAL(HW_Memory, "Failed to allocate {} MiB of backing memory", backing_size >> 20);
            return false;
        }
        backing_base = static_cast<u8*>(pfn_VirtualAlloc2(process, nullptr, backing_size, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0));
        if (!backing_base) {
            Release();
            LOG_CRITICAL(HW_Memory, "Failed to reserve {} MiB of virtual memory", backing_size >> 20);
            return false;
        }
        if (!MapBackingViews()) {
            LOG_CRITICAL(HW_Memory, "Failed to map {} MiB of virtual memory, error {}",
                         backing_size >> 20, GetLastError());
            Release();
            return false;
        }
        virtual_base = static_cast<u8*>(pfn_VirtualAlloc2(process, nullptr, virtual_size, MEM_RESERVE | MEM_RESERVE_PLACEHOLDER, PAGE_NOACCESS, nullptr, 0));
        if (!virtual_base) {
            Release();
            LOG_CRITICAL(HW_Memory, "Failed to reserve {} GiB of virtual memory", virtual_size >> 30);
            return false;
        }
        return true;
    }

    ~Impl() {
        Release();
    }

    void* Allocate(size_t size) {
        auto* ptr = VirtualAlloc(nullptr, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (ptr == nullptr) {
            LOG_CRITICAL(HW_Memory, "Failed to allocate fallback buffer with size {:#x}, error {}", size, GetLastError());
        }
        return ptr;
    }

    void Map(size_t virtual_offset, size_t host_offset, size_t length, MemoryPermission perms) {
        std::unique_lock lock{placeholder_mutex};
        if (!IsNiechePlaceholder(virtual_offset, length)) {
            Split(virtual_offset, length);
        }
        ASSERT(placeholders.find({virtual_offset, virtual_offset + length}) == placeholders.end());
        TrackPlaceholder(virtual_offset, host_offset, length);

        MapView(virtual_offset, host_offset, length);
    }

    void Unmap(size_t virtual_offset, size_t length) {
        std::scoped_lock lock{placeholder_mutex};

        while (UnmapOnePlaceholder(virtual_offset, length)) {
        }
    }

    void Protect(size_t virtual_offset, size_t length, bool read, bool write, bool execute) {
        DWORD new_flags{};
        if (read && write) {
            new_flags = PAGE_READWRITE;
        } else if (read && !write) {
            new_flags = PAGE_READONLY;
        } else if (!read && !write) {
            new_flags = PAGE_NOACCESS;
        } else {
            UNIMPLEMENTED_MSG("Protection flag combination read={} write={}", read, write);
        }
        const size_t virtual_end = virtual_offset + length;

        std::scoped_lock lock{placeholder_mutex};
        auto [it, end] = placeholders.equal_range({virtual_offset, virtual_end});
        while (it != end) {
            const size_t offset = (std::max)(it->lower(), virtual_offset);
            const size_t protect_length = (std::min)(it->upper(), virtual_end) - offset;
            DWORD old_flags{};
            if (!VirtualProtect(virtual_base + offset, protect_length, new_flags, &old_flags)) {
                LOG_CRITICAL(HW_Memory, "Failed to change virtual memory protect rules");
            }
            ++it;
        }
    }

    void EnableDirectMappedAddress() {
        UNREACHABLE();
    }

    const size_t backing_size;
    const size_t virtual_size;

    u8* backing_base{};
    u8* virtual_base{};

private:
    bool MapBackingViews() {
        backing_view_size = BackingViewSize;
        for (size_t offset = 0; offset + BackingViewSize < backing_size; offset += BackingViewSize) {
            if (!VirtualFreeEx(process, backing_base + offset, BackingViewSize,
                               MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
                LOG_WARNING(HW_Memory, "Failed to split the backing placeholder (error {}); "
                                       "mapping the backing as one view", GetLastError());
                VirtualFreeEx(process, backing_base, backing_size,
                              MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS);
                backing_view_size = backing_size;
                break;
            }
        }
        for (size_t offset = 0; offset < backing_size; offset += backing_view_size) {
            const size_t length = (std::min)(backing_view_size, backing_size - offset);
            void* const ret = pfn_MapViewOfFile3(backing_handle, process, backing_base + offset,
                                                 offset, length, MEM_REPLACE_PLACEHOLDER,
                                                 PAGE_READWRITE, nullptr, 0);
            if (ret != backing_base + offset) {
                return false;
            }
            backing_mapped_end = offset + length;
        }
        return true;
    }

    void Release() {
        if (!placeholders.empty()) {
            for (const auto& placeholder : placeholders) {
                if (!pfn_UnmapViewOfFile2(process, virtual_base + placeholder.lower(),
                                          MEM_PRESERVE_PLACEHOLDER)) {
                    LOG_CRITICAL(HW_Memory, "Failed to unmap virtual memory placeholder");
                }
            }
            Coalesce(0, virtual_size);
        }
        if (virtual_base) {
            if (!VirtualFree(virtual_base, 0, MEM_RELEASE)) {
                LOG_CRITICAL(HW_Memory, "Failed to free virtual memory");
            }
        }
        if (backing_base) {
            u8* const address = std::exchange(backing_base, nullptr);
            for (size_t offset = 0; offset < backing_mapped_end; offset += backing_view_size) {
                if (!pfn_UnmapViewOfFile2(process, address + offset, MEM_PRESERVE_PLACEHOLDER)) {
                    LOG_CRITICAL(HW_Memory, "Failed to unmap backing memory view");
                }
            }
            backing_mapped_end = 0;
            if (backing_size > BackingViewSize) {
                VirtualFreeEx(process, address, backing_size,
                              MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS);
            }
            if (!VirtualFreeEx(process, address, 0, MEM_RELEASE)) {
                LOG_CRITICAL(HW_Memory, "Failed to free backing memory");
            }
        }
        if (!CloseHandle(backing_handle)) {
            LOG_CRITICAL(HW_Memory, "Failed to free backing memory file handle");
        }
    }

    bool UnmapOnePlaceholder(size_t virtual_offset, size_t length) {
        const auto it = placeholders.find({virtual_offset, virtual_offset + length});
        const auto begin = placeholders.begin();
        const auto end = placeholders.end();
        if (it == end) {
            return false;
        }
        const size_t placeholder_begin = it->lower();
        const size_t placeholder_end = it->upper();
        const size_t unmap_begin = (std::max)(virtual_offset, placeholder_begin);
        const size_t unmap_end = (std::min)(virtual_offset + length, placeholder_end);
        ASSERT(unmap_begin >= placeholder_begin && unmap_begin < placeholder_end);
        ASSERT(unmap_end <= placeholder_end && unmap_end > placeholder_begin);

        const auto host_pointer_it = placeholder_host_pointers.find(placeholder_begin);
        ASSERT(host_pointer_it != placeholder_host_pointers.end());
        const size_t host_offset = host_pointer_it->second;

        const bool split_left = unmap_begin > placeholder_begin;
        const bool split_right = unmap_end < placeholder_end;

        if (!pfn_UnmapViewOfFile2(process, virtual_base + placeholder_begin,
                                  MEM_PRESERVE_PLACEHOLDER)) {
            LOG_CRITICAL(HW_Memory, "Failed to unmap placeholder");
        }

        if (split_left || split_right) {
            Split(unmap_begin, unmap_end - unmap_begin);
        }
        if (split_left) {
            MapView(placeholder_begin, host_offset, unmap_begin - placeholder_begin);
        }
        if (split_right) {
            MapView(unmap_end, host_offset + unmap_end - placeholder_begin,
                    placeholder_end - unmap_end);
        }

        size_t coalesce_begin = unmap_begin;
        if (!split_left) {
            coalesce_begin = it == begin ? 0 : std::prev(it)->upper();
            if (coalesce_begin != placeholder_begin) {
                Coalesce(coalesce_begin, unmap_end - coalesce_begin);
            }
        }
        if (!split_right) {
            const auto next = std::next(it);
            const size_t next_begin = next == end ? virtual_size : next->lower();
            if (placeholder_end != next_begin) {
                Coalesce(coalesce_begin, next_begin - coalesce_begin);
            }
        }
        UntrackPlaceholder(it);
        if (split_left) {
            TrackPlaceholder(placeholder_begin, host_offset, unmap_begin - placeholder_begin);
        }
        if (split_right) {
            TrackPlaceholder(unmap_end, host_offset + unmap_end - placeholder_begin,
                             placeholder_end - unmap_end);
        }
        return true;
    }

    void MapView(size_t virtual_offset, size_t host_offset, size_t length) {
        if (!pfn_MapViewOfFile3(backing_handle, process, virtual_base + virtual_offset, host_offset,
                                length, MEM_REPLACE_PLACEHOLDER, PAGE_READWRITE, nullptr, 0)) {
            LOG_CRITICAL(HW_Memory, "Failed to map placeholder");
        }
    }

    void Split(size_t virtual_offset, size_t length) {
        if (!VirtualFreeEx(process, reinterpret_cast<LPVOID>(virtual_base + virtual_offset), length,
                           MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
            LOG_CRITICAL(HW_Memory, "Failed to split placeholder");
        }
    }

    void Coalesce(size_t virtual_offset, size_t length) {
        if (!VirtualFreeEx(process, reinterpret_cast<LPVOID>(virtual_base + virtual_offset), length,
                           MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS)) {
            LOG_CRITICAL(HW_Memory, "Failed to coalesce placeholders");
        }
    }

    void TrackPlaceholder(size_t virtual_offset, size_t host_offset, size_t length) {
        placeholders.insert({virtual_offset, virtual_offset + length});
        placeholder_host_pointers.emplace(virtual_offset, host_offset);
    }

    void UntrackPlaceholder(boost::icl::separate_interval_set<size_t>::iterator it) {
        placeholder_host_pointers.erase(it->lower());
        placeholders.erase(it);
    }

    bool IsNiechePlaceholder(size_t virtual_offset, size_t length) const {
        const auto it = placeholders.upper_bound({virtual_offset, virtual_offset + length});
        if (it != placeholders.end() && it->lower() == virtual_offset + length) {
            return it == placeholders.begin() ? virtual_offset == 0
                                              : std::prev(it)->upper() == virtual_offset;
        }
        return false;
    }

    HANDLE process{};
    HANDLE backing_handle{};
    size_t backing_view_size{};
    size_t backing_mapped_end{};

    DynamicLibrary kernelbase_dll;
    PFN_CreateFileMapping2 pfn_CreateFileMapping2{};
    PFN_VirtualAlloc2 pfn_VirtualAlloc2{};
    PFN_MapViewOfFile3 pfn_MapViewOfFile3{};
    PFN_UnmapViewOfFile2 pfn_UnmapViewOfFile2{};

    std::mutex placeholder_mutex;
    boost::icl::separate_interval_set<size_t> placeholders;
    ::Common::unordered_map<size_t, size_t> placeholder_host_pointers;
};

#elif defined(__OPENORBIS__) || defined(__managarm__)
#else

#ifndef MAP_NOCORE
#define MAP_NOCORE 0
#endif

#if defined(__OHOS__)

constexpr uintptr_t AddressLimit = 1ULL << 39;
constexpr uintptr_t DirectStart = 1ULL << 36;

static void* ChooseVirtualBase(size_t virtual_size) {
    constexpr uintptr_t Hint = DirectStart - PageAlignment;
    if (virtual_size >= AddressLimit) {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    for (uintptr_t hint = Hint; hint <= AddressLimit - virtual_size; hint += 4ULL << 30) {
        void* const result = mmap(reinterpret_cast<void*>(hint), virtual_size, PROT_NONE,
                                  MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (result == MAP_FAILED) {
            break;
        }
        const auto start = reinterpret_cast<uintptr_t>(result);
        if (start >= Hint && start <= AddressLimit - virtual_size && start % HugePageSize != 0) {
            return result;
        }
        munmap(result, virtual_size);
    }
    errno = ENOMEM;
    return MAP_FAILED;
}

static bool CanPublishCode() {
    void* page = mmap(nullptr, PageAlignment, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS,
                      -1, 0);
    if (page == MAP_FAILED) {
        return false;
    }
    const bool ready = mprotect(page, PageAlignment, PROT_READ | PROT_EXEC) == 0 &&
                       mprotect(page, PageAlignment, PROT_READ | PROT_WRITE) == 0;
    return munmap(page, PageAlignment) == 0 && ready;
}

#elif defined(ARCHITECTURE_arm64)

static void* ChooseVirtualBase(size_t virtual_size) {
    constexpr uintptr_t Map39BitSize = (1ULL << 39);
    constexpr uintptr_t Map36BitSize = (1ULL << 36);

    std::mt19937_64 rng;

    const size_t lower = Map36BitSize / HugePageSize;
    const size_t upper = (Map39BitSize - virtual_size) / HugePageSize;
    const size_t range = upper - lower;

    for (int i = 0; i < 64; i++) {
        uintptr_t hint_address = ((rng() % range) + lower) * HugePageSize;

        void* map_pointer =
            mmap(reinterpret_cast<void*>(hint_address), virtual_size, PROT_READ | PROT_WRITE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_NOCORE, -1, 0);

        if (reinterpret_cast<uintptr_t>(map_pointer) == hint_address) {
            return map_pointer;
        }

        if (map_pointer != MAP_FAILED) {
            munmap(map_pointer, virtual_size);
        }
    }

    return MAP_FAILED;
}

#else

static void* ChooseVirtualBase(size_t virtual_size) {
#if defined(__FreeBSD__) || defined(__DragonFly__) || defined(__OpenBSD__) || defined(__sun__) || defined(__HAIKU__) || defined(__managarm__) || defined(__AIX__)
    void* virtual_base = mmap(nullptr, virtual_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_ALIGNED_SUPER | MAP_NOCORE, -1, 0);
    if (virtual_base != MAP_FAILED)
        return virtual_base;
#endif
    return mmap(nullptr, virtual_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_NOCORE, -1, 0);
}

#endif

#if defined(__sun__) || defined(__HAIKU__) || defined(__NetBSD__) || defined(__DragonFly__)
static int shm_open_anon(int flags, mode_t mode) {
    char name[16] = "/shm-";
    char *const limit = name + sizeof(name) - 1;
    *limit = '\0';
    char *start = name + strlen(name);
    for (int tries = 0; tries < 4; tries++) {
        struct timespec tv;
        clock_gettime(CLOCK_REALTIME, &tv);
        unsigned long r = (unsigned long)tv.tv_sec + (unsigned long)tv.tv_nsec;
        for (char *fill = start; fill < limit; r /= 8)
            *fill++ = '0' + (r % 8);
        int fd = shm_open(name, flags, mode);
        if (fd != -1) {
            if (shm_unlink(name) == -1) {
                int tmp = errno;
                close(fd);
                errno = tmp;
                return -1;
            }
            return fd;
        }
        if (errno != EEXIST)
            break;
    }
    return -1;
}
#elif defined(__OpenBSD__)
static int shm_open_anon(int flags, mode_t mode) {
    char name[16] = "/shm-XXXXXXXXXX";
    int fd;
    if ((fd = shm_mkstemp(name)) == -1)
        return -1;
    if (shm_unlink(name) == -1) {
        int tmp = errno;
        close(fd);
        errno = tmp;
        return -1;
    }
    return fd;
}
#endif

class HostMemory::Impl {
public:
    explicit Impl(size_t backing_size_, size_t virtual_size_)
        : backing_size{backing_size_}
        , virtual_size{virtual_size_}
    {}

#ifdef __linux__
    bool PunchHole(size_t offset, size_t length) {
        return fd >= 0 &&
               fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, static_cast<off_t>(offset),
                         static_cast<off_t>(length)) == 0;
    }

    bool IsHole(size_t offset, size_t length) const {
        if (fd < 0 || length == 0) {
            return false;
        }
        const off_t data = lseek(fd, static_cast<off_t>(offset), SEEK_DATA);
        if (data < 0) {
            return errno == ENXIO;
        }
        return static_cast<size_t>(data) >= offset + length;
    }
#endif

    bool Init() {
        long page_size = sysconf(_SC_PAGESIZE);
        if (page_size != 0x1000) {
            LOG_WARNING(HW_Memory, "Page size {:#x} is incompatible with 4K paging, disabling fastmem", page_size);
            return false;
        }
#if defined(__sun__) || defined(__HAIKU__) || defined(__NetBSD__) || defined(__DragonFly__)
        fd = shm_open_anon(O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
#elif defined(__OpenBSD__)
        fd = shm_open_anon(O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
#elif defined(__FreeBSD__)
        fd = shm_open(SHM_ANON, O_RDWR, 0600);
#elif defined(__APPLE__) || defined(__managarm__)
        char template_path[] = "/tmp/eden_mem_XXXXXX";
        fd = mkstemp(template_path);
        if (fd >= 0) {
            unlink(template_path);
        }
#else
        fd = memfd_create("HostMemory", 0);
#endif
        bool use_anon = false;
        if (fd < 0) {
            LOG_WARNING(Common_Memory, "memfd_create: {}", strerror(errno));
            use_anon = true;
        }
        if (!use_anon) {
            int ret = ftruncate(fd, backing_size);
            if (ret != 0) {
                LOG_WARNING(Common_Memory, "ftruncate: {} (likely out-of-emory)", strerror(errno));
                use_anon = true;
            }
        }
        if (use_anon) {
            LOG_WARNING(Common_Memory, "Using private mappings instead of shared ones");
            backing_base = static_cast<u8*>(mmap(nullptr, backing_size, PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_PRIVATE | MAP_NOCORE, -1, 0));
            if (fd >= 0) {
                close(fd);
                fd = -1;
            }
        } else {
            backing_base = static_cast<u8*>(mmap(nullptr, backing_size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_NOCORE, fd, 0));
        }
        if (backing_base == MAP_FAILED) {
            LOG_CRITICAL(HW_Memory, "mmap failed: {}", strerror(errno));
            return false;
        }

#if defined(__OHOS__)
        if (use_anon) {
            virtual_base = nullptr;
            return true;
        }
#endif
        virtual_base = virtual_map_base = static_cast<u8*>(ChooseVirtualBase(virtual_size));
#ifdef __OHOS__
        if (virtual_size == (1ULL << 38) + HugePageSize) {
            for (size_t capacity = 1ULL << 37; virtual_base == MAP_FAILED && capacity >= (1ULL << 35);
                 capacity /= 2) {
                virtual_size = capacity + HugePageSize;
                virtual_base = virtual_map_base = static_cast<u8*>(ChooseVirtualBase(virtual_size));
            }
        }
#endif
        if (virtual_base == MAP_FAILED) {
#if defined(__OHOS__)
            LOG_WARNING(HW_Memory, "Cannot reserve {:#x} bytes for fastmem, using page tables: {}",
                        virtual_size, strerror(errno));
            virtual_base = nullptr;
            return true;
#else
            LOG_CRITICAL(HW_Memory, "mmap failed: {}", strerror(errno));
            return false;
#endif
        }
#if defined(__OHOS__)
        const auto address = Common::AlignUp(reinterpret_cast<uintptr_t>(virtual_base), HugePageSize);
        can_execute = address >= DirectStart && CanPublishCode();
#else
#if defined(__linux__)
        madvise(virtual_base, virtual_size, MADV_HUGEPAGE);
#endif
        free_manager.SetAddressSpace(virtual_base, virtual_size);
#endif
        return true;
    }

    ~Impl() {
        Release();
    }

    void* Allocate(size_t size) {
        auto* ptr = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
        if (ptr == MAP_FAILED) {
            UNREACHABLE_MSG("Failed to allocate fallback buffer with size {:#x}, {}", size,
                            strerror(errno));
        }
        return ptr;
    }

#if defined(__OHOS__)
    bool can_execute{};
    std::atomic_bool mapping_failed{};
    uintptr_t direct_base{};

    void Fail(const char* operation, int error) {
        if (!mapping_failed.exchange(true, std::memory_order_relaxed)) {
            LOG_ERROR(HW_Memory, "Fastmem {} failed: {}", operation, strerror(error));
        }
    }

    bool Normalize(size_t& offset, size_t& length, size_t size, bool reset = false) {
        if (length == 0 || !virtual_base) {
            return false;
        }
        if (reset && offset == 0 && length == direct_base + size) {
            length = size;
        } else if (offset < direct_base || offset % PageAlignment || length % PageAlignment ||
                   length > SIZE_MAX - offset ||
                   (direct_base && offset + length > direct_base + size)) {
            Fail("virtual bounds", EINVAL);
            return false;
        } else {
            offset -= direct_base;
        }
        if (offset >= size) {
            return false;
        }
        length = Common::AlignDown(std::min(length, size - offset), PageAlignment);
        return length != 0;
    }

    void EnableDirectMappedAddress(uintptr_t address) {
        std::scoped_lock lock{mapping_mutex};
        if (!can_execute || (!direct_base && !mapped_regions.empty())) {
            Fail("direct view setup", EINVAL);
            return;
        }
        direct_base = address;
    }

    void Map(size_t offset, size_t source, size_t length, MemoryPermission perms) {
        std::scoped_lock lock{mapping_mutex};
        const bool write = True(perms & MemoryPermission::Write);
        const bool execute = direct_base && True(perms & MemoryPermission::Execute);
        if (write && execute) {
            Fail("writable code mapping", EPERM);
            return;
        }
        const int flags = (True(perms & MemoryPermission::Read) ? PROT_READ : 0) |
                          (write ? PROT_WRITE : 0);
        if (!MapShared(offset, source, length, flags)) {
            return;
        }
        const Interval range{offset, offset + length};
        code_regions.subtract(range);
        mapped_regions.set({range, direct_base ? static_cast<s64>(source) - static_cast<s64>(offset)
                                               : 0});
        if (execute) {
            PublishCode(range);
        }
    }

    void Unmap(size_t offset, size_t length) {
        std::scoped_lock lock{mapping_mutex};
        if (mmap(virtual_base + offset, length, PROT_NONE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) == MAP_FAILED) {
            Fail("guard restoration", errno);
            return;
        }
        const Interval range{offset, offset + length};
        mapped_regions.erase(range);
        code_regions.subtract(range);
    }

    void Protect(size_t offset, size_t length, bool read, bool write, bool execute,
                 bool preserve_code = false) {
        std::scoped_lock lock{mapping_mutex};
        const Interval range{offset, offset + length};
        if (direct_base && execute) {
            if (write) {
                Fail("writable code protection", EPERM);
            } else {
                PublishCode(range);
            }
            return;
        }
        const int flags = (read ? PROT_READ : 0) | (write ? PROT_WRITE : 0);
        if (!code_regions.empty()) {
            auto [it, end] = code_regions.equal_range(range);
            if (preserve_code) {
                size_t cursor = offset;
                for (; it != end; ++it) {
                    if (cursor < it->lower()) {
                        ProtectData({cursor, it->lower()}, flags);
                    }
                    cursor = it->upper();
                }
                if (cursor < range.upper()) {
                    ProtectData({cursor, range.upper()}, flags);
                }
                return;
            }
            for (; it != end; ++it) {
                const Interval overlap{std::max(offset, it->lower()),
                                       std::min(offset + length, it->upper())};
                if (!VisitMappings(overlap, [&](size_t begin, size_t source, size_t bytes) {
                        return MapShared(begin, source, bytes, flags);
                    })) {
                    return;
                }
            }
            code_regions.subtract(range);
        }
        ProtectData(range, flags);
    }
#else
    void Map(size_t virtual_offset, size_t host_offset, size_t length, MemoryPermission perms) {
        AdjustMap(&virtual_offset, &length);

        free_manager.AllocateBlock(virtual_base + virtual_offset, length);

        int prot_flags = PROT_NONE;
        if (True(perms & MemoryPermission::Read))
            prot_flags |= PROT_READ;
        if (True(perms & MemoryPermission::Write))
            prot_flags |= PROT_WRITE;
#ifdef ARCHITECTURE_arm64
        if (True(perms & MemoryPermission::Execute))
            prot_flags |= PROT_EXEC;
#endif
        int flags = (fd >= 0 ? MAP_SHARED : MAP_PRIVATE) | MAP_FIXED;
        void* ret = mmap(virtual_base + virtual_offset, length, prot_flags, flags, fd, host_offset);
        ASSERT_MSG(ret != MAP_FAILED, "mmap: {} {}", strerror(errno), fd);
    }

    void Unmap(size_t virtual_offset, size_t length) {

        AdjustMap(&virtual_offset, &length);

        auto [merged_pointer, merged_size] =
            free_manager.FreeBlock(virtual_base + virtual_offset, length);

        void* ret = mmap(merged_pointer, merged_size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        ASSERT_MSG(ret != MAP_FAILED, "mmap: {}", strerror(errno));
    }

    void Protect(size_t virtual_offset, size_t length, bool read, bool write, bool execute) {
        AdjustMap(&virtual_offset, &length);

        int flags = PROT_NONE;
        if (read) {
            flags |= PROT_READ;
        }
        if (write) {
            flags |= PROT_WRITE;
        }
#ifdef HAS_NCE
        if (execute) {
            flags |= PROT_EXEC;
        }
#endif
        int ret = mprotect(virtual_base + virtual_offset, length, flags);
        ASSERT_MSG(ret == 0, "mprotect failed: {}", strerror(errno));
    }

    void EnableDirectMappedAddress() {
        virtual_base = nullptr;
    }
#endif

    const size_t backing_size;
    size_t virtual_size;

    u8* backing_base{reinterpret_cast<u8*>(MAP_FAILED)};
    u8* virtual_base{reinterpret_cast<u8*>(MAP_FAILED)};
    u8* virtual_map_base{reinterpret_cast<u8*>(MAP_FAILED)};

private:
    void Release() {
        if (virtual_map_base != MAP_FAILED) {
            int ret = munmap(virtual_map_base, virtual_size);
            ASSERT_MSG(ret == 0, "munmap failed: {}", strerror(errno));
        }

        if (backing_base != MAP_FAILED) {
            int ret = munmap(backing_base, backing_size);
            ASSERT_MSG(ret == 0, "munmap failed: {}", strerror(errno));
        }

        if (fd != -1) {
            int ret = close(fd);
            ASSERT_MSG(ret == 0, "close failed: {}", strerror(errno));
        }
    }

#if defined(__OHOS__)
    using Mappings = boost::icl::interval_map<size_t, s64, boost::icl::partial_enricher>;
    using Interval = Mappings::interval_type;

    void ProtectData(const Interval& range, int flags) {
        auto [it, end] = mapped_regions.equal_range(range);
        for (; it != end; ++it) {
            const size_t begin = std::max(range.lower(), it->first.lower());
            const size_t bytes = std::min(range.upper(), it->first.upper()) - begin;
            if (mprotect(virtual_base + begin, bytes, flags) != 0) {
                Fail("data protection", errno);
                return;
            }
        }
    }

    bool MapShared(size_t offset, size_t source, size_t length, int flags) {
        if (mmap(virtual_base + offset, length, flags, MAP_SHARED | MAP_FIXED, fd,
                 static_cast<off_t>(source)) == MAP_FAILED) {
            Fail("shared mapping", errno);
            return false;
        }
        return true;
    }

    template <typename Visit>
    bool VisitMappings(const Interval& range, Visit visit) {
        size_t cursor = range.lower();
        auto [it, end] = mapped_regions.equal_range(range);
        for (; it != end; ++it) {
            if (it->first.lower() > cursor) {
                break;
            }
            const auto source = static_cast<size_t>(static_cast<s64>(cursor) + it->second);
            const size_t next = std::min(range.upper(), it->first.upper());
            if (!visit(cursor, source, next - cursor)) {
                return false;
            }
            cursor = next;
        }
        if (cursor != range.upper()) {
            Fail("unmapped code range", EFAULT);
            return false;
        }
        return true;
    }

    void PublishCode(const Interval& range) {
        if (!VisitMappings(range, [](size_t, size_t, size_t) { return true; })) {
            return;
        }
        boost::icl::interval_set<size_t> pending;
        pending.add(range);
        auto [first, last] = code_regions.equal_range(range);
        for (; first != last; ++first) {
            pending.subtract(*first);
        }
        for (const auto& part : pending) {
            u8* const dest = virtual_base + part.lower();
            const size_t size = part.upper() - part.lower();
            if (mmap(dest, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
                     -1, 0) == MAP_FAILED) {
                Fail("private code allocation", errno);
                return;
            }
            VisitMappings(part, [&](size_t offset, size_t source, size_t length) {
                std::memcpy(virtual_base + offset, backing_base + source, length);
                return true;
            });
            __builtin___clear_cache(reinterpret_cast<char*>(dest),
                                    reinterpret_cast<char*>(dest + size));
            if (mprotect(dest, size, PROT_READ | PROT_EXEC) != 0) {
                const int error = errno;
                mprotect(dest, size, PROT_NONE);
                Fail("code publication", error);
                return;
            }
            code_regions.add(part);
        }
    }
#else
    void AdjustMap(size_t* virtual_offset, size_t* length) {
        if (virtual_base != nullptr) {
            return;
        }

        size_t intended_start = *virtual_offset;
        size_t intended_end = intended_start + *length;
        size_t address_space_start = reinterpret_cast<size_t>(virtual_map_base);
        size_t address_space_end = address_space_start + virtual_size;

        if (address_space_start > intended_end || intended_start > address_space_end) {
            *virtual_offset = 0;
            *length = 0;
        } else {
            *virtual_offset = (std::max)(intended_start, address_space_start);
            *length = (std::min)(intended_end, address_space_end) - *virtual_offset;
        }
    }
#endif

    int fd{-1};
#if defined(__OHOS__)
    std::mutex mapping_mutex;
    Mappings mapped_regions;
    boost::icl::interval_set<size_t> code_regions;
#else
    FreeRegionManager free_manager{};
#endif
};

#endif

class HostMemory::PinState {
public:
    std::mutex mutex;
    std::map<std::pair<size_t, size_t>, u32> counts;
    std::map<size_t, size_t> merged;
    bool dirty{false};
    std::atomic<bool> has_pins{false};
};

HostMemory::HostMemory(size_t backing_size_, size_t virtual_size_)
    : backing_size(backing_size_)
    , virtual_size(virtual_size_)
    , num_granules(Common::DivCeil(backing_size_, size_t{1} << GranuleShift))
    , pin_state(std::make_unique<PinState>())
{
    granules = std::make_unique<std::atomic<u8>[]>(num_granules);
#if defined(__OPENORBIS__) || defined(__managarm__)
    LOG_WARNING(HW_Memory, "Platform doesn't support fastmem");
    backing_base = static_cast<u8*>(mmap(nullptr, backing_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    virtual_base = nullptr;
#else
#if defined(__OHOS__)
    const size_t window = std::min(virtual_size, AddressLimit);
#else
    const size_t window = virtual_size;
#endif
    impl = std::make_unique<HostMemory::Impl>(AlignUp(backing_size, PageAlignment),
                                             AlignUp(window, PageAlignment) + HugePageSize);
    if (impl->Init()) {
        backing_base = impl->backing_base;
        virtual_base = impl->virtual_base;
        if (virtual_base) {
#ifdef __OHOS__
            virtual_size = std::min(virtual_size, impl->virtual_size - HugePageSize);
#endif
            virtual_base = reinterpret_cast<u8*>(Common::AlignUp(uintptr_t(virtual_base), HugePageSize));
            virtual_base_offset = virtual_base - impl->virtual_base;
        }
    } else {
        LOG_WARNING(HW_Memory, "Platform can support fastmem, but can't create it");
        fallback_buffer = true;
        backing_base = static_cast<u8*>(impl->Allocate(backing_size));
        virtual_base = nullptr;
        impl.reset();
    }
#endif
}

HostMemory::~HostMemory() {
#ifdef _WIN32
    if (fallback_buffer) {
        VirtualFree(backing_base, backing_size, MEM_RELEASE);
    }
#else
    if (fallback_buffer) {
        munmap(backing_base, backing_size);
    }
#endif
}

HostMemory::HostMemory(HostMemory&&) noexcept = default;

HostMemory& HostMemory::operator=(HostMemory&&) noexcept = default;

void HostMemory::Map(size_t virtual_offset, size_t host_offset, size_t length, MemoryPermission perms, bool separate_heap) {
#if !(defined(__OPENORBIS__) || defined(__managarm__))
#if defined(__OHOS__)
    if (!impl || !impl->Normalize(virtual_offset, length, virtual_size)) {
        return;
    }
    if (host_offset % PageAlignment || host_offset > backing_size ||
        length > backing_size - host_offset) {
        impl->Fail("backing bounds", EINVAL);
        return;
    }
#endif
    ASSERT(virtual_offset % PageAlignment == 0);
    ASSERT(host_offset % PageAlignment == 0);
    ASSERT(length % PageAlignment == 0);
    ASSERT(virtual_offset + length <= virtual_size);
    ASSERT(host_offset + length <= backing_size);
    if (length == 0 || !virtual_base || !impl) {
        return;
    }
    impl->Map(virtual_offset + virtual_base_offset, host_offset, length, perms);
#endif
}

void HostMemory::Unmap(size_t virtual_offset, size_t length, bool separate_heap) {
#if !(defined(__OPENORBIS__) || defined(__managarm__))
#if defined(__OHOS__)
    if (!impl || !impl->Normalize(virtual_offset, length, virtual_size, true)) {
        return;
    }
#endif
    ASSERT(virtual_offset % PageAlignment == 0);
    ASSERT(length % PageAlignment == 0);
    ASSERT(virtual_offset + length <= virtual_size);
    if (length == 0 || !virtual_base || !impl) {
        return;
    }
    impl->Unmap(virtual_offset + virtual_base_offset, length);
#endif
}

void HostMemory::Protect(size_t virtual_offset, size_t length, MemoryPermission perm) {
#if !(defined(__OPENORBIS__) || defined(__managarm__))
#if defined(__OHOS__)
    if (!impl || !impl->Normalize(virtual_offset, length, virtual_size)) {
        return;
    }
#endif
    ASSERT(virtual_offset % PageAlignment == 0);
    ASSERT(length % PageAlignment == 0);
    ASSERT(virtual_offset + length <= virtual_size);
    if (length == 0 || !virtual_base || !impl) {
        return;
    }
    const bool read = True(perm & MemoryPermission::Read);
    const bool write = True(perm & MemoryPermission::Write);
    const bool execute = True(perm & MemoryPermission::Execute);
    impl->Protect(virtual_offset + virtual_base_offset, length, read, write, execute);
#endif
}

#if defined(__OHOS__)
void HostMemory::ProtectDataOnly(size_t virtual_offset, size_t length, MemoryPermission perms) {
    if (!impl || !impl->Normalize(virtual_offset, length, virtual_size)) {
        return;
    }
    impl->Protect(virtual_offset + virtual_base_offset, length, True(perms & MemoryPermission::Read),
                  True(perms & MemoryPermission::Write), false, true);
}
#endif

namespace {
std::atomic<int> g_cold_hint_override{[] {
    const char* const value = std::getenv("EDEN_NX2_COLD_HINT");
    if (value == nullptr || value[0] == '\0') {
        return -1;
    }
    const std::string_view mode{value};
    if (mode == "0" || mode == "off") {
        return static_cast<int>(Settings::ColdHintMode::Off);
    }
    if (mode == "low" || mode == "2") {
        return static_cast<int>(Settings::ColdHintMode::WhenRamIsLow);
    }
    return static_cast<int>(Settings::ColdHintMode::Always);
}()};

const char* ColdHintModeName(Settings::ColdHintMode mode) {
    switch (mode) {
    case Settings::ColdHintMode::Off:
        return "off";
    case Settings::ColdHintMode::WhenRamIsLow:
        return "when RAM is low";
    case Settings::ColdHintMode::Always:
        return "always";
    }
    return "?";
}

bool ReadMemoryIsLow() {
#ifdef _WIN32
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (!GlobalMemoryStatusEx(&status)) {
        return false;
    }
    const u64 floor = std::max<u64>(u64{1} << 30, status.ullTotalPhys / 10);
    return status.ullAvailPhys < floor;
#elif defined(__linux__)
    const auto read_file = [](const char* path) {
        std::string text;
        if (FILE* const file = std::fopen(path, "r")) {
            char buffer[4096];
            const size_t size = std::fread(buffer, 1, sizeof(buffer) - 1, file);
            std::fclose(file);
            text.assign(buffer, size);
        }
        return text;
    };
    const auto stalled = [&](const std::string& path) {
        const std::string pressure = read_file(path.c_str());
        const size_t at = pressure.find("some avg10=");
        return at != std::string::npos && std::strtod(pressure.c_str() + at + 11, nullptr) > 5.0;
    };
    static const std::string cgroup_pressure = [&] {
        const std::string self = read_file("/proc/self/cgroup");
        const size_t at = self.find("0::");
        if (at == std::string::npos) {
            return std::string{};
        }
        const size_t end = self.find('\n', at);
        return "/sys/fs/cgroup" + self.substr(at + 3, end - at - 3) + "/memory.pressure";
    }();
    if ((!cgroup_pressure.empty() && stalled(cgroup_pressure)) ||
        stalled("/proc/pressure/memory")) {
        return true;
    }
    const std::string meminfo = read_file("/proc/meminfo");
    const auto field = [&](const char* name) -> u64 {
        const size_t at = meminfo.find(name);
        return at == std::string::npos
                   ? 0
                   : std::strtoull(meminfo.c_str() + at + std::strlen(name), nullptr, 10) * 1024;
    };
    const u64 total = field("MemTotal:");
    const u64 available = field("MemAvailable:");
    if (total == 0 || available == 0) {
        return false;
    }
    const u64 low_floor = std::clamp<u64>(total / 5, u64{2} << 30, u64{4} << 30);
    return available < low_floor;
#else
    return false;
#endif
}
}

Settings::ColdHintMode ColdHintModeInEffect() {
    const int override_value = g_cold_hint_override.load(std::memory_order_relaxed);
    return override_value < 0 ? Settings::values.cold_hint_mode.GetValue()
                              : static_cast<Settings::ColdHintMode>(override_value);
}

void OverrideColdHintMode(Settings::ColdHintMode mode) {
    g_cold_hint_override.store(static_cast<int>(mode), std::memory_order_relaxed);
    LOG_INFO(Common_Memory, "Cold hints: {}", ColdHintModeName(mode));
}

bool MemoryIsLow() {
    using Clock = std::chrono::steady_clock;
    static std::atomic<s64> checked_at{};
    static std::atomic<bool> low{};
    const s64 now = Clock::now().time_since_epoch().count();
    const s64 last = checked_at.load(std::memory_order_relaxed);
    if (last == 0 || now - last >= std::chrono::nanoseconds{std::chrono::seconds{1}}.count()) {
        checked_at.store(now, std::memory_order_relaxed);
        const bool is_low = ReadMemoryIsLow();
        if (is_low != low.exchange(is_low, std::memory_order_relaxed)) {
            LOG_INFO(Common_Memory, "System memory {}", is_low ? "low" : "no longer low");
        }
    }
    return low.load(std::memory_order_relaxed);
}

ColdHintAction HostMemory::HintCold(size_t physical_offset, size_t length,
                                    std::optional<size_t> virtual_offset) const {
    if (length == 0 || backing_base == nullptr) {
        return ColdHintAction::None;
    }
    const Settings::ColdHintMode mode = ColdHintModeInEffect();
    if (mode == Settings::ColdHintMode::Off) {
        return ColdHintAction::None;
    }
    const bool page_out = mode == Settings::ColdHintMode::Always || MemoryIsLow();
#if defined(_WIN32)
    if (!page_out) {
        return ColdHintAction::None;
    }
#elif !defined(__linux__) || !defined(MADV_COLD) || !defined(MADV_PAGEOUT)
    return ColdHintAction::None;
#endif
    static constexpr size_t Piece = size_t{8} << 20;
    static constexpr auto Budget = std::chrono::milliseconds{2};
    const auto hint = [page_out](u8* address, size_t bytes) {
        auto slice_start = std::chrono::steady_clock::now();
        for (size_t done = 0; done < bytes;) {
            const size_t size = std::min(Piece, bytes - done);
#ifdef _WIN32
            VirtualUnlock(address + done, size);
#elif defined(__linux__) && defined(MADV_COLD) && defined(MADV_PAGEOUT)
            madvise(address + done, size, page_out ? MADV_PAGEOUT : MADV_COLD);
#endif
            done += size;
            if (page_out && std::chrono::steady_clock::now() - slice_start >= Budget) {
                std::this_thread::sleep_for(std::chrono::milliseconds{2});
                slice_start = std::chrono::steady_clock::now();
            }
        }
    };
#ifdef _WIN32
    ForEachBackingView(physical_offset, length, [&](size_t offset, size_t part) {
        hint(backing_base + offset, part);
    });
#else
    hint(backing_base + physical_offset, length);
#endif
#if defined(__OHOS__)
    if (virtual_offset && impl && impl->direct_base) {
        if (*virtual_offset < impl->direct_base) {
            virtual_offset.reset();
        } else {
            *virtual_offset -= impl->direct_base;
        }
    }
#endif
    if (virtual_offset && virtual_base && *virtual_offset <= virtual_size &&
        length <= virtual_size - *virtual_offset) {
        hint(virtual_base + *virtual_offset, length);
    }
    return page_out ? ColdHintAction::PagedOut : ColdHintAction::MarkedCold;
}

bool HostMemory::PinHostRange(const void* host, size_t length) {
    if (host == nullptr || length == 0 || backing_base == nullptr) {
        return false;
    }
    const uintptr_t base = reinterpret_cast<uintptr_t>(backing_base);
    const uintptr_t address = reinterpret_cast<uintptr_t>(host);
    if (address < base || address - base >= backing_size) {
        return false;
    }
    const uintptr_t end = address + length;
    if (end < address || end - base > backing_size) {
        return false;
    }
    PinBackingRange(static_cast<size_t>(address - base), length);
    return true;
}

void HostMemory::UnpinHostRange(const void* host, size_t length) {
    if (host == nullptr || length == 0 || backing_base == nullptr) {
        return;
    }
    const uintptr_t base = reinterpret_cast<uintptr_t>(backing_base);
    const uintptr_t address = reinterpret_cast<uintptr_t>(host);
    if (address < base || address - base >= backing_size) {
        return;
    }
    const uintptr_t end = address + length;
    if (end < address || end - base > backing_size) {
        return;
    }
    UnpinBackingRange(static_cast<size_t>(address - base), length);
}

void HostMemory::PinBackingRange(size_t physical_offset, size_t length) {
    if (pin_state == nullptr || length == 0 || physical_offset >= backing_size) {
        return;
    }
    length = (std::min)(length, backing_size - physical_offset);
    std::scoped_lock lock{pin_state->mutex};
    ++pin_state->counts[{physical_offset, physical_offset + length}];
    pin_state->dirty = true;
    pin_state->has_pins.store(true, std::memory_order_release);
}

void HostMemory::UnpinBackingRange(size_t physical_offset, size_t length) {
    if (pin_state == nullptr || length == 0 || physical_offset >= backing_size) {
        return;
    }
    length = (std::min)(length, backing_size - physical_offset);
    std::scoped_lock lock{pin_state->mutex};
    const auto it = pin_state->counts.find({physical_offset, physical_offset + length});
    if (it == pin_state->counts.end()) {
        return;
    }
    if (--it->second == 0) {
        pin_state->counts.erase(it);
    }
    pin_state->dirty = true;
    if (pin_state->counts.empty()) {
        pin_state->merged.clear();
        pin_state->dirty = false;
        pin_state->has_pins.store(false, std::memory_order_release);
    }
}

bool HostMemory::IsBackingPinned(size_t begin, size_t end) {
    if (pin_state == nullptr || !pin_state->has_pins.load(std::memory_order_acquire) ||
        begin >= end) {
        return false;
    }
    std::scoped_lock lock{pin_state->mutex};
    if (pin_state->dirty) {
        pin_state->merged.clear();
        for (const auto& [range, count] : pin_state->counts) {
            if (count == 0) {
                continue;
            }
            if (!pin_state->merged.empty()) {
                const auto last = std::prev(pin_state->merged.end());
                if (range.first <= last->second) {
                    last->second = (std::max)(last->second, range.second);
                    continue;
                }
            }
            pin_state->merged.emplace(range.first, range.second);
        }
        pin_state->dirty = false;
    }
    auto it = pin_state->merged.upper_bound(begin);
    if (it != pin_state->merged.begin()) {
        const auto previous = std::prev(it);
        if (previous->second > begin) {
            return true;
        }
    }
    return it != pin_state->merged.end() && it->first < end;
}

void HostMemory::ClearBackingRegion(size_t physical_offset, size_t length, u32 fill_value) {
    if (length == 0) {
        return;
    }
    MarkUsed(physical_offset, length);
    if (fill_value != 0) {
        std::memset(backing_base + physical_offset, fill_value, length);
        MarkDirty(physical_offset, length);
        return;
    }
#ifdef __linux__
    static const bool punch = [] {
        const char* value = std::getenv("EDEN_PUNCH_HOLE");
        return value == nullptr || value[0] != '0';
    }();
#endif
    const size_t end = physical_offset + length;
    for (size_t offset = physical_offset; offset < end;) {
        const size_t index = offset >> GranuleShift;
        const size_t granule_begin = index << GranuleShift;
        const size_t granule_end = granule_begin + (size_t{1} << GranuleShift);
        const size_t clear_end = (std::min)(granule_end, end);
        if ((granules[index].load(std::memory_order_acquire) & GranuleDirty) != 0) {
            const bool whole = offset == granule_begin && clear_end == granule_end;
            bool cleared = false;
#ifdef __linux__
            cleared = whole && punch && impl &&
                      !IsBackingPinned(granule_begin, granule_end) &&
                      impl->PunchHole(granule_begin, granule_end - granule_begin);
#endif
            if (!cleared) {
                std::memset(backing_base + offset, 0, clear_end - offset);
            }
            if (whole) {
                granules[index].fetch_and(static_cast<u8>(~GranuleDirty), std::memory_order_release);
            }
        }
        offset = clear_end;
    }
}

void HostMemory::MarkUsed(size_t physical_offset, size_t length) {
    if (length == 0) {
        return;
    }
    const size_t last = (physical_offset + length - 1) >> GranuleShift;
    for (size_t index = physical_offset >> GranuleShift; index <= last; ++index) {
        if ((granules[index].load(std::memory_order_relaxed) & GranuleUsed) == 0) {
            granules[index].fetch_or(GranuleUsed, std::memory_order_release);
        }
    }
}

void HostMemory::MarkDirty(size_t physical_offset, size_t length) {
    if (length == 0) {
        return;
    }
    const size_t last = (physical_offset + length - 1) >> GranuleShift;
    for (size_t index = physical_offset >> GranuleShift; index <= last; ++index) {
        granules[index].fetch_or(GranuleDirty, std::memory_order_release);
    }
}

void HostMemory::ForgetContents() {
    for (size_t index = 0; index < num_granules; ++index) {
        if ((granules[index].load(std::memory_order_relaxed) & GranuleUsed) != 0) {
            granules[index].fetch_or(GranuleDirty, std::memory_order_release);
        }
    }
}

bool HostMemory::IsBackingHole(size_t physical_offset, size_t length) const {
#ifdef __linux__
    return impl && physical_offset + length <= backing_size && impl->IsHole(physical_offset, length);
#else
    return false;
#endif
}

size_t HostMemory::VirtualSize() const noexcept {
#if defined(__OHOS__)
    if (impl) {
        return virtual_size + impl->direct_base;
    }
#endif
    return virtual_size;
}

bool HostMemory::SupportsDirectExecution() const noexcept {
#if defined(__OHOS__)
    return impl && impl->can_execute && !MappingFailed();
#elif defined(HAS_NCE)
    return virtual_base != nullptr;
#else
    return false;
#endif
}

bool HostMemory::MappingFailed() const noexcept {
#if defined(__OHOS__)
    return impl && impl->mapping_failed.load(std::memory_order_relaxed);
#else
    return false;
#endif
}

void HostMemory::EnableDirectMappedAddress() {
#if defined(__OHOS__)
    if (impl) {
        impl->EnableDirectMappedAddress(reinterpret_cast<uintptr_t>(virtual_base));
    }
#elif !(defined(__OPENORBIS__) || defined(__managarm__))
    if (impl) {
        impl->EnableDirectMappedAddress();
        virtual_size += reinterpret_cast<uintptr_t>(virtual_base);
    }
#endif
}

}
