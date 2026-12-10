// SPDX-License-Identifier: GPL-2.0-only
// KaihenRoCommand_ProtectSpareCode and KaihenRoCommand_WriteSpareCode
// against a mocked process: a page of code that runs, four pages of code
// with no access and a page of data. Checks that only whole pages of the
// code with no access are written and protected, and that a page that was
// given an access is not taken again.
#include <cassert>
#include <cstring>

#include "../source/process_memory.h"
#include "../source/results.h"
#include "../source/spare_code.h"
#include "../../libkaihen/include/kaihen/protocol.h"
extern "C" {
#include <switch/kernel/virtmem.h>
#include <switch/arm/cache.h>
}

namespace {

constexpr Handle Process = 42;
constexpr u64 PageSize = 0x1000;
constexpr u64 Base = 0x80000000; // Page 0: code that runs. Pages 1-4: spare. Page 5: data.
constexpr u32 Pages = 6;

alignas(4096) u8 g_process[Pages * PageSize];
u32 g_type[Pages] = {MemType_CodeStatic, MemType_CodeStatic, MemType_CodeStatic,
                     MemType_CodeStatic, MemType_CodeStatic, MemType_CodeMutable};
u32 g_perm[Pages] = {Perm_Rx, Perm_None, Perm_None, Perm_None, Perm_None, Perm_Rw};
u32 g_maps, g_unmaps, g_published_bytes;
alignas(4096) u8 g_view[Pages * PageSize];
u64 g_view_source, g_view_size;

} // namespace

// Neighbouring pages of one type and access are one region, as the kernel
// reports them.
Result svcQueryProcessMemory(MemoryInfo* info, u32* page, Handle process, u64 address) {
    assert(process == Process);
    *info = {};
    *page = 0;
    if (address < Base || address >= Base + sizeof(g_process)) {
        info->addr = address & ~(PageSize - 1);
        info->size = PageSize;
        return 0;
    }
    u32 first = (address - Base) / PageSize, last = first;
    while (first && g_type[first - 1] == g_type[first] && g_perm[first - 1] == g_perm[first])
        first--;
    while (last + 1 < Pages && g_type[last + 1] == g_type[last] && g_perm[last + 1] == g_perm[last])
        last++;
    *info = {Base + first * PageSize, (last - first + 1) * PageSize, g_type[first], 0, g_perm[first], 0, 0, 0};
    return 0;
}

Result svcSetProcessMemoryPermission(Handle process, u64 address, u64 size, u32 permission) {
    assert(process == Process && address >= Base && !((address | size) & (PageSize - 1)));
    for (u64 at = address; at < address + size; at += PageSize) {
        const u32 index = (at - Base) / PageSize;
        assert(index < Pages && g_type[index] == MemType_CodeStatic);
        g_perm[index] = permission;
        if (permission == Perm_Rw)
            g_type[index] = MemType_CodeMutable;
    }
    return 0;
}

extern "C" void virtmemLock(void) {}
extern "C" void virtmemUnlock(void) {}
extern "C" void* virtmemFindAslr(size_t size, size_t alignment) {
    assert(size && size <= sizeof(g_view) && alignment == PageSize);
    return g_view;
}

Result svcMapProcessMemory(void* local, Handle process, u64 address, u64 size) {
    assert(local == g_view && process == Process && !g_view_size);
    assert(!(address & (PageSize - 1)) && size && !(size & (PageSize - 1)));
    assert(address >= Base && address + size <= Base + sizeof(g_process));
    std::memcpy(g_view, g_process + (address - Base), size);
    g_view_source = address;
    g_view_size = size;
    g_maps++;
    return 0;
}

Result svcUnmapProcessMemory(void* local, Handle process, u64 address, u64 size) {
    assert(local == g_view && process == Process && address == g_view_source && size == g_view_size);
    std::memcpy(g_process + (address - Base), g_view, size);
    g_view_size = 0;
    g_unmaps++;
    return 0;
}

extern "C" void armDCacheClean(void*, size_t size) { g_published_bytes += size; }
extern "C" void armICacheInvalidate(void*, size_t) {}

int main() {
    static u8 bytes[2 * PageSize + 8];
    for (u64 i = 0; i < sizeof(bytes); i++)
        bytes[i] = u8(i * 13 + 1);
    const u64 spare = Base + PageSize;

    // Malformed requests, and ranges that are not spare code, change nothing.
    assert(roWriteSpareCode(Process, spare, nullptr, 8) == RoResult_BadRequest);
    assert(roWriteSpareCode(Process, spare, bytes, 0) == RoResult_BadRequest);
    assert(roWriteSpareCode(Process, spare + 4, bytes, 8) == RoResult_BadRequest);
    assert(roWriteSpareCode(Process, spare, bytes, KAIHEN_SPARE_CODE_MAX_WRITE + 1) == RoResult_BadRequest);
    assert(roWriteSpareCode(Process, Base, bytes, 8) == RoResult_BadRequest);                 // code that runs
    assert(roWriteSpareCode(Process, Base + 5 * PageSize, bytes, 8) == RoResult_BadRequest);  // data
    assert(roWriteSpareCode(Process, Base + 4 * PageSize, bytes, PageSize + 1) == RoResult_BadRequest);  // past the region
    assert(roProtectSpareCode(Process, spare, PageSize, Perm_Rw | Perm_X) == RoResult_BadRequest);
    assert(roProtectSpareCode(Process, spare, PageSize, Perm_None) == RoResult_BadRequest);
    assert(roProtectSpareCode(Process, spare, PageSize + 4, Perm_R) == RoResult_BadRequest);
    assert(roProtectSpareCode(Process, spare, 0, Perm_R) == RoResult_BadRequest);
    assert(roProtectSpareCode(Process, Base, PageSize, Perm_Rw) == RoResult_BadRequest);
    assert(roProtectSpareCode(Process, Base, 2 * PageSize, Perm_Rw) == RoResult_BadRequest);
    assert(roProtectSpareCode(Process, spare, 5 * PageSize, Perm_Rw) == RoResult_BadRequest);
    assert(g_maps == 0 && g_perm[1] == Perm_None && g_process[PageSize] == 0);

    // A write of a page and some bytes lands in the spare pages, through a
    // view of whole pages that is unmapped again.
    assert(roWriteSpareCode(Process, spare + PageSize, bytes, PageSize + 8) == 0);
    assert(g_maps == 1 && g_unmaps == 1 && g_published_bytes >= PageSize + 8);
    assert(!std::memcmp(g_process + 2 * PageSize, bytes, PageSize + 8));
    assert(g_process[PageSize] == 0 && g_process[3 * PageSize + 8] == 0);

    // The written pages become code that runs and data that is read.
    assert(roProtectSpareCode(Process, spare + PageSize, PageSize, Perm_Rx) == 0);
    assert(roProtectSpareCode(Process, spare + 2 * PageSize, PageSize, Perm_R) == 0);
    assert(g_perm[2] == Perm_Rx && g_perm[3] == Perm_R && g_perm[1] == Perm_None && g_perm[4] == Perm_None);

    // A page that has an access is not spare any more.
    assert(roWriteSpareCode(Process, spare + PageSize, bytes, 8) == RoResult_BadRequest);
    assert(roProtectSpareCode(Process, spare + PageSize, PageSize, Perm_Rw) == RoResult_BadRequest);
    assert(roProtectSpareCode(Process, spare, 2 * PageSize, Perm_Rw) == RoResult_BadRequest);

    // The rest becomes the process's data, and stays so.
    assert(roProtectSpareCode(Process, spare, PageSize, Perm_Rw) == 0);
    assert(roProtectSpareCode(Process, spare + 3 * PageSize, PageSize, Perm_Rw) == 0);
    assert(g_type[1] == MemType_CodeMutable && g_type[4] == MemType_CodeMutable);
    assert(roProtectSpareCode(Process, spare, PageSize, Perm_Rx) == RoResult_BadRequest);
    assert(roWriteSpareCode(Process, spare, bytes, 8) == RoResult_BadRequest);
    return 0;
}
