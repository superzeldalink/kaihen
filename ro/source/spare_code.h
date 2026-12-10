// SPDX-License-Identifier: GPL-2.0-only
// KaihenRoCommand_ProtectSpareCode and KaihenRoCommand_WriteSpareCode: a
// client's use of the pages of its own code that have no access.
//
// Loader keeps such pages after the modules of a Switch program on a
// Switch 2: the modules that run the program there and the pages after them
// are 512 MB together, whatever the modules' size. The process is charged
// for the pages and can do nothing with them. RO gives them an access, as
// Loader gives a module's segments theirs, and writes what the client
// wants in them first, for the pages that the client will not be able to
// write.
#pragma once

#include <switch/types.h>

/**
 * @brief Sets the access of whole pages within one region of @p process's
 *        static code that has no access.
 * @param permission Perm_R, Perm_Rw or Perm_Rx.
 * @return RoResult_BadRequest for another range, region or permission.
 */
Result roProtectSpareCode(Handle process, u64 address, u64 size, u64 permission);

/**
 * @brief Copies @p size bytes to the page-aligned @p address within one
 *        region of @p process's static code that has no access, and
 *        publishes them as code.
 * @return RoResult_BadRequest for another range or region, or more than
 *         KAIHEN_SPARE_CODE_MAX_WRITE bytes.
 */
Result roWriteSpareCode(Handle process, u64 address, const void* bytes, u64 size);
