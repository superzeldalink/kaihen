// SPDX-License-Identifier: GPL-2.0-only
#include "spare_code.h"

#include <cstring>
extern "C" {
#include <switch/kernel/svc.h>
}
#include "../../libkaihen/include/kaihen/protocol.h"
#include "process_memory.h"
#include "results.h"

namespace {

constexpr u64 PageMask = 0xfff;

/// Whether [address, address + size) is whole pages within one region of
/// the process's static code that has no access and is not borrowed.
Result checkSpareRange(Handle process, u64 address, u64 size) {
    if (!address || !size || ((address | size) & PageMask) || address > UINT64_MAX - size)
        return RoResult_BadRequest;

    MemoryInfo info = {};
    u32 page = 0;
    const Result rc = svcQueryProcessMemory(&info, &page, process, address);
    if (R_FAILED(rc))
        return rc;
    if (info.type != MemType_CodeStatic || info.perm != Perm_None || info.attr ||
        !roIsRangeInRegion(info, address, size))
        return RoResult_BadRequest;
    return 0;
}

} // namespace

Result roProtectSpareCode(Handle process, u64 address, u64 size, u64 permission) {
    if (permission != Perm_R && permission != Perm_Rw && permission != Perm_Rx)
        return RoResult_BadRequest;
    const Result rc = checkSpareRange(process, address, size);
    if (R_FAILED(rc))
        return rc;
    return svcSetProcessMemoryPermission(process, address, size, static_cast<u32>(permission));
}

Result roWriteSpareCode(Handle process, u64 address, const void* bytes, u64 size) {
    if (!bytes || !size || size > KAIHEN_SPARE_CODE_MAX_WRITE)
        return RoResult_BadRequest;
    Result rc = checkSpareRange(process, address, (size + PageMask) & ~PageMask);
    if (R_FAILED(rc))
        return rc;

    RoMappedRange view;
    rc = roMapProcessRange(process, address, size, &view);
    if (R_FAILED(rc))
        return rc;
    std::memcpy(view.bytes, bytes, size);
    roPublishCode(view.bytes, size);
    return roUnmapProcessRange(process, view);
}
