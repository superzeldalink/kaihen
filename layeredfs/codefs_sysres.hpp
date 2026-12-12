// SPDX-License-Identifier: GPL-2.0-only
// (sysres) A title's system resource size, set without a copy of its
// main.npdm: /kaihen/contents/<program id>/sysres holds a figure of
// megabytes, and the title's code mounts serve its own main.npdm with that
// size in the word at 0x14 of the META header, the field before the ACID and
// ACI0 that Loader takes the process's system resource from. The rest of the
// file is the game's own. codefs_mount.cpp reads the setting and
// codefs_sysres_runtime.cpp serves the file; these two helpers are shared
// with the host tests.
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace LayeredFs {

/// The system resource size's place in main.npdm (the META header's +0x14).
inline constexpr uint64_t SystemResourceSizeOffset = 0x14;
/// The longest setting file read: a figure and a line ending.
inline constexpr uint64_t SystemResourceSettingCapacity = 8;

/// The size in bytes that a setting's text asks for, or 0 when the text is
/// not an even figure of megabytes from 2 to 510 (the system takes the size
/// in steps of 2 MB), optionally followed by spaces or a line ending.
inline uint32_t parseSystemResourceSetting(const uint8_t* text, size_t size) {
    if (!text || !size || size > SystemResourceSettingCapacity) return 0;
    uint32_t megabytes = 0;
    size_t index = 0;
    for (; index < size && text[index] >= '0' && text[index] <= '9'; index++)
        megabytes = megabytes * 10 + (text[index] - '0');
    if (!index || index > 3) return 0;
    for (; index < size; index++) {
        const uint8_t c = text[index];
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') return 0;
    }
    if (megabytes < 2 || megabytes > 510 || (megabytes & 1)) return 0;
    return megabytes << 20;
}

/// Puts @p size_bytes, little-endian, in the bytes of a read of main.npdm
/// that fall on the system resource size: @p data holds @p count bytes read
/// from @p offset.
inline void overlaySystemResourceSize(uint8_t* data, uint64_t offset,
                                      uint64_t count, uint32_t size_bytes) {
    if (!data) return;
    for (uint64_t byte = 0; byte < 4; byte++) {
        const uint64_t at = SystemResourceSizeOffset + byte;
        if (at >= offset && at - offset < count)
            data[at - offset] = static_cast<uint8_t>(size_bytes >> (8 * byte));
    }
}

} // namespace LayeredFs
