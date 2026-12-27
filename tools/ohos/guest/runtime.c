// SPDX-License-Identifier: GPL-3.0-or-later

#include <string.h>
#include "internal.h"
#include "kernel/svc.h"
#include "runtime/diag.h"
#include "runtime/hosversion.h"
#include "services/applet.h"
#include "services/sm.h"

static uintptr_t heap, limit;
static Service applet, proxy, controller, window;
static u64 resource;

void virtmemSetup(void);
void tide_main(void);

void* memset(void* ptr, int byte, size_t size) {
    u8* out = ptr;
    for (size_t i = 0; i < size; ++i) out[i] = byte;
    return ptr;
}

void* memcpy(void* restrict ptr, const void* restrict src, size_t size) {
    u8* out = ptr;
    const u8* in = src;
    for (size_t i = 0; i < size; ++i) out[i] = in[i];
    return ptr;
}

size_t strlen(const char* s) {
    size_t i = 0;
    while (s[i]) ++i;
    return i;
}

char* strncpy(char* restrict dest, const char* restrict src, size_t size) {
    size_t i = 0;
    for (; i < size && src[i]; ++i) dest[i] = src[i];
    for (; i < size; ++i) dest[i] = 0;
    return dest;
}

void* __libnx_aligned_alloc(size_t alignment, size_t size) {
    uintptr_t begin = (heap + alignment - 1) & ~(alignment - 1);
    if (begin < heap || begin > limit || size > limit - begin) return NULL;
    heap = begin + size;
    return (void*)begin;
}

void* __libnx_alloc(size_t size) {
    return __libnx_aligned_alloc(16, size);
}

void __libnx_free(void* ptr) {
    (void)ptr;
}

uintptr_t __libnx_virtmem_rng(void) {
    static uintptr_t sequence = 987654321;
    sequence = sequence * 6364136223846793005ul + 1;
    return sequence >> 16;
}

void diagAbortWithResult(Result result) {
    char msg[] = "Star Tide: failure 00000000\n";
    for (int i = 0; i < 8; ++i) {
        msg[sizeof(msg) - 3 - i] = "0123456789ABCDEF"[(result >> (4 * i)) & 15];
    }
    svcOutputDebugString(msg, sizeof(msg) - 1);
    svcExitProcess();
}

void tide_check(Result result) {
    if (R_FAILED(result)) diagAbortWithResult(result);
}

AppletType appletGetAppletType(void) {
    return AppletType_Application;
}

u64 appletGetAppletResourceUserId(void) {
    return resource;
}

Result appletCreateManagedDisplayLayer(u64* layer) {
    return serviceDispatchOut(&controller, 40, *layer);
}

void tide_start(Handle thread) {
    getThreadVars()->magic = THREADVARS_MAGIC;
    getThreadVars()->handle = thread;
    void* start;
    const size_t size = 16 * 1024 * 1024;
    tide_check(svcSetHeapSize(&start, size));
    heap = (uintptr_t)start;
    limit = heap + size;
    virtmemSetup();
    hosversionSet(MAKEHOSVERSION(9, 0, 0));
    tide_check(smInitialize());
    tide_check(smGetService(&applet, "appletOE"));
    tide_check(serviceConvertToDomain(&applet));
    u64 reserved = 0;
    tide_check(serviceDispatchIn(&applet, 0, reserved, .in_send_pid = true,
                                 .in_num_handles = 1, .in_handles = {CUR_PROCESS_HANDLE},
                                 .out_num_objects = 1, .out_objects = &proxy));
    tide_check(serviceDispatch(&proxy, 1, .out_num_objects = 1, .out_objects = &controller));
    tide_check(serviceDispatch(&proxy, 2, .out_num_objects = 1, .out_objects = &window));
    tide_check(serviceDispatchOut(&window, 1, resource));
    tide_check(serviceDispatch(&window, 10));
    tide_main();
    serviceClose(&window);
    serviceClose(&controller);
    serviceClose(&proxy);
    serviceClose(&applet);
    smExit();
}
