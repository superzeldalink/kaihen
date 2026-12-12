// SPDX-License-Identifier: GPL-2.0-only
// (sysres) The game's own main.npdm with the system resource size of its
// sysres setting (codefs_sysres.hpp): a virtual file bound to the native
// file, whose reads are the native file's but for the word at 0x14.
#include "codefs_sysres.hpp"
#include "codefs_virtual_file.hpp"

extern "C" {
extern uintptr_t layeredfsFsBlockManager __attribute__((visibility("hidden")));
extern LayeredFs::CodeFsBindingTable* layeredfsCodeFsBindings
    __attribute__((visibility("hidden")));
}

namespace LayeredFs {
namespace {

/// FS's block allocator hands out blocks of this size (as for an IPS view).
constexpr uint64_t StateAllocationSize = 0x1000;

struct PolicyFileState {
    void* file;
    FsBlockMethods blocks;
    uint32_t size_bytes;
};

uint32_t readPolicy(void* view, uint64_t* count, int64_t offset,
                    const CodeFsFileBuffer* buffer, int64_t size,
                    uint32_t option) {
    const auto* state = static_cast<const PolicyFileState*>(view);
    const uint32_t result = nativeCodeFsFileMethods().read(
        state->file, count, offset, buffer, size, option);
    if (!result && count && buffer && buffer->data && offset >= 0 &&
        *count <= buffer->capacity)
        overlaySystemResourceSize(static_cast<uint8_t*>(buffer->data),
                                  static_cast<uint64_t>(offset), *count,
                                  state->size_bytes);
    return result;
}

uint32_t sizePolicy(void* view, int64_t* size) {
    return nativeCodeFsFileMethods().get_size(
        static_cast<const PolicyFileState*>(view)->file, size);
}

/// The binding's reference to the native file is dropped here, after the
/// last virtual reader has left.
void destroyPolicy(void* view) {
    auto* state = static_cast<PolicyFileState*>(view);
    const FsBlockMethods blocks = state->blocks;
    nativeCodeFsFileMethods().release(state->file);
    blocks.release(blocks.manager, state, StateAllocationSize);
}

} // namespace
} // namespace LayeredFs

/// Binds the native main.npdm @p file, just opened by Loader, to a virtual
/// file with @p size_bytes as its system resource size. A file that cannot
/// be bound stays native. (The view was made only after the identity check
/// read this file's META header and its ACI0.)
extern "C" void layeredfsTryResizeCodeFsPolicy(void* file,
                                               uint32_t size_bytes) {
    using namespace LayeredFs;
    if (!file || !size_bytes || !layeredfsFsBlockManager ||
        !layeredfsCodeFsBindings) return;
    const FsBlockMethods blocks = fsBlockMethods();
    void* memory = nullptr;
    if (blocks.allocate(blocks.manager, &memory, StateAllocationSize) ||
        !memory) return;
    auto* state = static_cast<PolicyFileState*>(memory);
    state->file = file;
    state->blocks = blocks;
    state->size_bytes = size_bytes;
    CodeFsVirtualFileOps ops = {};
    ops.read = readPolicy;
    ops.get_size = sizePolicy;
    ops.destroy = destroyPolicy;
    // bindVirtualFile takes the binding's reference to the native file only
    // when it succeeds.
    if (!bindVirtualFile(file, state, ops))
        blocks.release(blocks.manager, state, StateAllocationSize);
}
