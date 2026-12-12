// SPDX-License-Identifier: GPL-2.0-only
#include "codefs_mount.hpp"

#include "codefs_sysres.hpp"
#include "signed_policy.hpp"

#include "program_id.hpp"

namespace LayeredFs {
namespace {

constexpr char Hex[] = "0123456789abcdef";
constexpr char PathPrefix[] = "/kaihen/contents/";
constexpr char PathSuffix[] = "/exefs";
/// (r-launch) The folder an R launch of the title reads: its main.npdm and
/// its stubs (prepareCodeFsHomebrewMount).
constexpr char HomebrewSuffix[] = "/homebrew";
/// (r-launch) In a system title's homebrew folder: its modules are replaced
/// with nx-hbloader in R launches (prepareCodeFsCompanionMount).
constexpr char CompanionStubSuffix[] = "/homebrew/all.stub";
/// (sysres) The title's system resource setting (codefs_sysres.hpp).
constexpr char SystemResourceSuffix[] = "/sysres";
constexpr char PatchRoot[] = "/kaihen/exefs_patches";

struct PatchVisitorContext {
    CodeFsMountWorkspace* workspace;
};

bool isPatchName(const char* relative_path) {
    if (!relative_path || relative_path[0] != '/') return false;
    const char* filename = nullptr;
    for (const char* cursor = relative_path + 1; *cursor; cursor++) {
        if (*cursor == '/') {
            if (filename) return false;
            filename = cursor + 1;
        }
    }
    if (!filename || filename == relative_path + 1) return false;

    size_t length = 0;
    while (length <= 70 && filename[length]) length++;
    size_t extension = 0;
    if (length >= 6 && filename[length - 6] == '.' &&
        filename[length - 5] == 'i' && filename[length - 4] == 'p' &&
        filename[length - 3] == 's' && filename[length - 2] == '3' &&
        filename[length - 1] == '2') extension = 6;
    else if (length >= 4 && filename[length - 4] == '.' &&
             filename[length - 3] == 'i' && filename[length - 2] == 'p' &&
             filename[length - 1] == 's') extension = 4;
    const size_t digits = length - extension;
    if (!extension || digits < 2 || digits > 64 || (digits & 1))
        return false;
    for (size_t index = 0; index < digits; index++) {
        const char ch = filename[index];
        if (!((ch >= '0' && ch <= '9') ||
              (ch >= 'a' && ch <= 'f') ||
              (ch >= 'A' && ch <= 'F'))) return false;
    }
    return true;
}

bool recordPatch(void* context, const char* full_path,
                 const char* relative_path, uint64_t size) {
    if (!isPatchName(relative_path)) return true;
    auto& workspace = *static_cast<PatchVisitorContext*>(context)->workspace;
    if (workspace.patch_count == CodeFsMaxPatches) return false;
    CodeFsPatchFile& patch = workspace.patches[workspace.patch_count];
    size_t index = 0;
    while (index < sizeof(patch.path) && full_path[index]) {
        patch.path[index] = full_path[index];
        index++;
    }
    if (index == sizeof(patch.path)) return false;
    patch.path[index] = '\0';
    patch.size = size;
    workspace.patch_count++;
    return true;
}

void scanPatchRoot(void* sd_filesystem,
                   const CodeFsDirectoryMethods& methods,
                   CodeFsMountWorkspace* workspace) {
    PatchVisitorContext visitor = {workspace};
    const SdTreeScanResult scan = scanSdTree(
        sd_filesystem, PatchRoot, methods, &workspace->directory_entry,
        workspace->patch_scan_path, CodeFsMaxPatches * 4,
        recordPatch, &visitor);
    // A missing patch root is ordinary. A malformed or unreadable root
    // contributes no patches; the native CodeFS remains available.
    if (scan.status != SdTreeScanStatus::Success) workspace->patch_count = 0;
}

bool formatLoosePath(char (&path)[CodeFsModPathCapacity], uint64_t program_id,
                     const char* suffix = PathSuffix, bool system = false) {
    // The folder is named after the program ID with its last three hex
    // digits cleared, as contentsFolderId in storage_bindings.cpp names it.
    // (r-launch) A system title's folder has its whole ID.
    if (!system && !isApplicationProgramId(program_id)) return false;
    const uint64_t base_id = system ? program_id : program_id & ~0xfffull;
    size_t position = 0;
    for (size_t index = 0; PathPrefix[index]; index++) {
        path[position++] = PathPrefix[index];
    }
    for (int shift = 60; shift >= 0; shift -= 4) {
        path[position++] = Hex[(base_id >> shift) & 0xf];
    }
    for (size_t index = 0; suffix[index]; index++) {
        path[position++] = suffix[index];
    }
    path[position] = '\0';
    return true;
}

void makeSpecs(const CodeFsScannedFile* files, size_t count,
               CodeFsFileSpec* specs) {
    for (size_t index = 0; index < count; index++) {
        specs[index] = {files[index].name, files[index].size};
    }
}

/// The package path: the exefs folder's path followed by ".nsp".
bool formatPackagePath(const char (&loose_path)[CodeFsModPathCapacity],
                       char (&path)[CodeFsModPathCapacity]) {
    constexpr char Suffix[] = ".nsp";
    size_t position = 0;
    for (; loose_path[position]; position++) {
        path[position] = loose_path[position];
    }
    if (position + sizeof(Suffix) > CodeFsModPathCapacity) return false;
    for (size_t index = 0; index < sizeof(Suffix); index++) {
        path[position + index] = Suffix[index];
    }
    return true;
}

/// Whether name ends in ".stub": it is then cut in place to the name it
/// hides ("subsdk9.stub" to "subsdk9").
bool cutStubName(char* name) {
    constexpr char Suffix[] = ".stub";
    constexpr size_t SuffixLength = sizeof(Suffix) - 1;
    size_t length = 0;
    while (name[length]) length++;
    bool stub = length > SuffixLength;
    for (size_t position = 0; stub && position < SuffixLength; position++) {
        stub = name[length - SuffixLength + position] == Suffix[position];
    }
    if (stub) name[length - SuffixLength] = '\0';
    return stub;
}

/// Splits the exefs folder's files into loose files and stubs. A stub's name
/// is cut in place to the name it hides ("subsdk9.stub" to "subsdk9").
void splitStubs(CodeFsMountWorkspace* workspace, size_t* loose_count,
                size_t* stub_count) {
    *loose_count = 0;
    *stub_count = 0;
    for (size_t index = 0; index < workspace->loose_count; index++) {
        CodeFsScannedFile& file = workspace->loose_files[index];
        if (cutStubName(file.name)) {
            workspace->stub_names[(*stub_count)++] = file.name;
        } else {
            workspace->loose_specs[(*loose_count)++] = {file.name, file.size};
        }
    }
}

constexpr char LoosePolicyName[] = "main.npdm";
using LoosePolicyPath = char[CodeFsModPathCapacity + sizeof(LoosePolicyName) + 1];

/// The exefs folder's main.npdm: loose_path, '/' and the name.
void formatLoosePolicyPath(const CodeFsMountWorkspace* workspace,
                           LoosePolicyPath& path) {
    size_t used = 0;
    for (; used < CodeFsModPathCapacity - 1 && workspace->loose_path[used];
         used++)
        path[used] = workspace->loose_path[used];
    path[used++] = '/';
    for (size_t index = 0; index < sizeof(LoosePolicyName); index++)
        path[used++] = LoosePolicyName[index];
}

/// True when the exefs folder has a main.npdm with the native ACID and ACI0.
bool hasLoosePolicy(void* native_filesystem, void* sd_filesystem,
                    const CodeFsFileMethods& methods,
                    const CodeFsMountWorkspace* workspace,
                    size_t loose_count) {
    bool found = false;
    for (size_t index = 0; index < loose_count && !found; index++) {
        const char* name = workspace->loose_specs[index].name;
        size_t position = 0;
        while (position < sizeof(LoosePolicyName) &&
               name[position] == LoosePolicyName[position] && name[position])
            position++;
        found = position == sizeof(LoosePolicyName) - 1 && !name[position];
    }
    if (!found) return false;
    LoosePolicyPath path;
    formatLoosePolicyPath(workspace, path);
    return sameSignedCodeFsPolicy(native_filesystem, sd_filesystem, path,
                                  methods);
}

void makePackageSpecs(CodeFsMountWorkspace* workspace) {
    for (size_t index = 0; index < workspace->package_count; index++) {
        const CodeFsPackageFile& file = workspace->package_files[index];
        workspace->package_specs[index] = {file.name, file.size};
    }
}

void resetWorkspace(CodeFsMountWorkspace* workspace) {
    workspace->view_count = 0;
    workspace->loose_count = 0;
    workspace->package_count = 0;
    workspace->has_package = false;
    workspace->patch_count = 0;
    workspace->native_count = 0;
    workspace->system_resource_size = 0;
    workspace->program_id = 0;
    workspace->rtld_path[0] = '\0';
    workspace->rtld_as_main = false;
    workspace->rtld_as_all = false;
    workspace->module_path[0] = '\0';
}

/// The size of a file on SD, or false when it cannot be opened.
bool sdFileSize(void* sd_filesystem, const CodeFsFileMethods& methods,
                const char* path, uint64_t* size) {
    void* file = nullptr;
    CodeFsFileOutput output = {&file};
    if (methods.open(sd_filesystem, &output, path, 1) || !file)
        return false;
    int64_t signed_size = 0;
    const bool sized = !methods.get_size(file, &signed_size) && signed_size > 0;
    methods.release(file);
    *size = static_cast<uint64_t>(signed_size);
    return sized;
}

/// (sysres) The system resource size, in bytes, that the title's sysres file
/// asks for, or 0 without a valid one.
uint32_t readSystemResourceSetting(void* sd_filesystem,
                                   const CodeFsFileMethods& methods,
                                   uint64_t program_id) {
    char path[CodeFsModPathCapacity];
    if (!formatLoosePath(path, program_id, SystemResourceSuffix)) return 0;
    void* file = nullptr;
    CodeFsFileOutput output = {&file};
    if (methods.open(sd_filesystem, &output, path, 1) || !file) return 0;
    uint8_t text[SystemResourceSettingCapacity];
    int64_t size = 0;
    uint64_t count = 0;
    const CodeFsFileBuffer buffer = {text, sizeof(text)};
    const bool read = !methods.get_size(file, &size) && size > 0 &&
        static_cast<uint64_t>(size) <= sizeof(text) &&
        !methods.read(file, &count, 0, &buffer, size, 0) &&
        count == static_cast<uint64_t>(size);
    methods.release(file);
    return read ? parseSystemResourceSetting(text, count) : 0;
}

} // namespace

CodeFsMountResult prepareCodeFsHomebrewMount(
    void* native_filesystem, void* sd_filesystem,
    uint64_t requested_program_id, const CodeFsFileMethods& file_methods,
    const CodeFsDirectoryMethods& directory_methods,
    CodeFsMountWorkspace* workspace) {
    const CodeFsScanResult no_scan = {CodeFsScanStatus::InvalidInput, 0};
    if (!native_filesystem || !sd_filesystem || !workspace) {
        return {CodeFsMountStatus::InvalidInput,
                CodeFsIdentityStatus::InvalidInput, no_scan,
                CodeFsViewResult::InvalidInput};
    }
    resetWorkspace(workspace);

    const CodeFsIdentityResult identity = readCodeFsIdentity(
        native_filesystem, file_methods);
    if (identity.status != CodeFsIdentityStatus::Success) {
        return {CodeFsMountStatus::NativeOnly, identity.status, no_scan,
                CodeFsViewResult::InvalidInput};
    }
    if (identity.program_id != requested_program_id) {
        return {CodeFsMountStatus::NativeOnly,
                CodeFsIdentityStatus::RequestedProgramMismatch, no_scan,
                CodeFsViewResult::InvalidInput};
    }
    uint64_t loader_size = 0;
    if (!identity.is_64bit ||
        !sdFileSize(sd_filesystem, file_methods, HomebrewLoaderPath, &loader_size)) {
        return {CodeFsMountStatus::NativeOnly, identity.status, no_scan,
                CodeFsViewResult::InvalidInput};
    }
    workspace->program_id = identity.program_id;
    // (sysres) As in the mod view, so that both serve the same main.npdm.
    workspace->system_resource_size = readSystemResourceSetting(
        sd_filesystem, file_methods, identity.program_id);

    size_t native_count = 0;
    const CodeFsScanResult native_scan = scanCodeFsDirectory(
        native_filesystem, "/", directory_methods,
        &workspace->directory_entry, workspace->native_files,
        CodeFsMaxFiles, &native_count);
    if (native_scan.status != CodeFsScanStatus::Success) {
        return {CodeFsMountStatus::NativeOnly, identity.status, native_scan,
                CodeFsViewResult::InvalidInput};
    }

    // One loose file, rtld, opened from rtld_path (codefs_runtime.cpp).
    workspace->loose_specs[0] = {"rtld", loader_size};
    size_t loose_count = 1;
    size_t position = 0;
    for (; HomebrewLoaderPath[position]; position++)
        workspace->rtld_path[position] = HomebrewLoaderPath[position];
    workspace->rtld_path[position] = '\0';
    // (r-launch) The title's homebrew folder, read by R launches only, may
    // have stubs and a main.npdm. A stub leaves that module of the game out;
    // with main.stub, nx-hbloader is served as main as well (Loader needs a
    // main, and the game's is never run). A main.npdm with the game's own
    // ACID and ACI0 replaces the game's, as one in exefs/ does for a mod
    // view: only the fields before them, like the system resource size, are
    // its own. It is opened from loose_path (codefs_runtime.cpp).
    size_t stub_count = 0;
    bool loose_policy = false;
    if (formatLoosePath(workspace->loose_path, identity.program_id,
                        HomebrewSuffix)) {
        size_t folder_count = 0;
        const CodeFsScanResult folder = scanCodeFsDirectory(
            sd_filesystem, workspace->loose_path, directory_methods,
            &workspace->directory_entry, workspace->loose_files,
            CodeFsMaxFiles, &folder_count);
        if (folder.status != CodeFsScanStatus::Success) folder_count = 0;
        for (size_t index = 0; index < folder_count; index++) {
            char* const name = workspace->loose_files[index].name;
            if (!cutStubName(name)) continue;
            workspace->stub_names[stub_count++] = name;
            if (name[0] == 'm' && name[1] == 'a' && name[2] == 'i' &&
                name[3] == 'n' && !name[4] && !workspace->rtld_as_main) {
                workspace->rtld_as_main = true;
                workspace->loose_specs[loose_count++] = {"main", loader_size};
            }
        }
        LoosePolicyPath policy_path;
        formatLoosePolicyPath(workspace, policy_path);
        uint64_t policy_size = 0;
        loose_policy =
            sdFileSize(sd_filesystem, file_methods, policy_path, &policy_size) &&
            sameSignedCodeFsPolicy(native_filesystem, sd_filesystem,
                                   policy_path, file_methods);
        if (loose_policy)
            workspace->loose_specs[loose_count++] = {LoosePolicyName,
                                                     policy_size};
    }
    if (!loose_policy) workspace->loose_path[0] = '\0';
    makeSpecs(workspace->native_files, native_count, workspace->native_specs);
    const CodeFsViewSources sources = {
        workspace->native_specs, native_count,
        nullptr, 0, false,
        workspace->loose_specs, loose_count,
        workspace->stub_names, stub_count,
        loose_policy,
    };
    size_t view_count = 0;
    const CodeFsViewResult view_result = buildCodeFsView(
        sources, workspace->view, CodeFsMaxFiles, &view_count);
    if (view_result != CodeFsViewResult::Success) {
        workspace->rtld_path[0] = '\0';
        workspace->rtld_as_main = false;
        return {CodeFsMountStatus::NativeOnly, identity.status, native_scan,
                view_result};
    }
    workspace->native_count = native_count;
    workspace->view_count = view_count;
    return {CodeFsMountStatus::Ready, identity.status, native_scan,
            view_result};
}

CodeFsMountResult prepareCodeFsCompanionMount(
    void* native_filesystem, void* sd_filesystem,
    uint64_t requested_program_id, const CodeFsFileMethods& file_methods,
    const CodeFsDirectoryMethods& directory_methods,
    CodeFsMountWorkspace* workspace) {
    const CodeFsScanResult no_scan = {CodeFsScanStatus::InvalidInput, 0};
    CodeFsMountResult result = {CodeFsMountStatus::NativeOnly,
                                CodeFsIdentityStatus::Success, no_scan,
                                CodeFsViewResult::InvalidInput};
    resetWorkspace(workspace);
    uint64_t size = 0;
    uint64_t loader_size = 0;
    if (!formatLoosePath(workspace->loose_path, requested_program_id,
                         CompanionStubSuffix, true) ||
        !sdFileSize(sd_filesystem, file_methods, workspace->loose_path, &size) ||
        !sdFileSize(sd_filesystem, file_methods, HomebrewLoaderPath, &loader_size))
        return result;
    workspace->loose_path[0] = '\0';
    size_t native_count = 0;
    result.scan = scanCodeFsDirectory(
        native_filesystem, "/", directory_methods,
        &workspace->directory_entry, workspace->native_files,
        CodeFsMaxFiles, &native_count);
    if (result.scan.status != CodeFsScanStatus::Success) return result;
    // Every file without an extension is a module: nx-hbloader in its place.
    size_t loose_count = 0;
    for (size_t index = 0; index < native_count; index++) {
        const char* const name = workspace->native_files[index].name;
        bool module = true;
        for (size_t position = 0; name[position]; position++)
            if (name[position] == '.') module = false;
        if (module) workspace->loose_specs[loose_count++] = {name, loader_size};
    }
    makeSpecs(workspace->native_files, native_count, workspace->native_specs);
    const CodeFsViewSources sources = {
        workspace->native_specs, native_count,
        nullptr, 0, false,
        workspace->loose_specs, loose_count,
        workspace->stub_names, 0,
        false,
    };
    size_t view_count = 0;
    result.view_result = buildCodeFsView(sources, workspace->view, CodeFsMaxFiles,
                                  &view_count);
    if (result.view_result != CodeFsViewResult::Success) return result;
    size_t position = 0;
    for (; HomebrewLoaderPath[position]; position++)
        workspace->rtld_path[position] = HomebrewLoaderPath[position];
    workspace->rtld_path[position] = '\0';
    workspace->rtld_as_all = true;
    workspace->program_id = requested_program_id;
    workspace->native_count = native_count;
    workspace->view_count = view_count;
    result.status = CodeFsMountStatus::Ready;
    return result;
}

CodeFsMountResult prepareCodeFsMount(void* native_filesystem,
                                     void* sd_filesystem,
                                     uint64_t requested_program_id,
                                     const CodeFsFileMethods& file_methods,
                                     const CodeFsDirectoryMethods& directory_methods,
                                     CodeFsMountWorkspace* workspace,
                                     bool add_module) {
    const CodeFsScanResult no_scan = {CodeFsScanStatus::InvalidInput, 0};
    if (!native_filesystem || !sd_filesystem || !workspace) {
        return {CodeFsMountStatus::InvalidInput,
                CodeFsIdentityStatus::InvalidInput, no_scan,
                CodeFsViewResult::InvalidInput};
    }

    resetWorkspace(workspace);
    if (!formatLoosePath(workspace->loose_path, requested_program_id) ||
        !formatPackagePath(workspace->loose_path, workspace->package_path)) {
        return {CodeFsMountStatus::NativeOnly,
                CodeFsIdentityStatus::NotChecked, no_scan,
                CodeFsViewResult::InvalidInput};
    }

    // The requested ID is only a path candidate. We read the signed policy
    // and compare its ID before publishing any replacement.
    scanPatchRoot(sd_filesystem, directory_methods, workspace);
    size_t loose_count = 0;
    const CodeFsScanResult loose_scan = scanCodeFsDirectory(
        sd_filesystem, workspace->loose_path, directory_methods,
        &workspace->directory_entry, workspace->loose_files,
        CodeFsMaxFiles, &loose_count);
    if (loose_scan.status != CodeFsScanStatus::Success) loose_count = 0;
    // A malformed package is ignored, as an absent one is.
    size_t package_count = 0;
    workspace->has_package = readCodeFsPackage(
        sd_filesystem, workspace->package_path, file_methods,
        workspace->package_files, CodeFsMaxFiles, &package_count) ==
        CodeFsPackageStatus::Success;
    // (sysres) Read before the identity check, as the mods are; the ID it
    // was read for is checked with them below.
    workspace->system_resource_size = readSystemResourceSetting(
        sd_filesystem, file_methods, requested_program_id);
    const bool has_mods = loose_count || workspace->has_package ||
        workspace->patch_count || workspace->system_resource_size;
    // Switch 2 games run with 04 program IDs.
    uint64_t module_size = 0;
    const bool module = add_module && (requested_program_id >> 56) == 0x04 &&
        sdFileSize(sd_filesystem, file_methods, AttachModulePath, &module_size);
    if (!has_mods && !module) {
        return {CodeFsMountStatus::NativeOnly,
                CodeFsIdentityStatus::NotChecked, loose_scan,
                CodeFsViewResult::InvalidInput};
    }

    const CodeFsIdentityResult identity = readCodeFsIdentity(
        native_filesystem, file_methods);
    if (identity.status != CodeFsIdentityStatus::Success) {
        return {CodeFsMountStatus::NativeOnly, identity.status, loose_scan,
                CodeFsViewResult::InvalidInput};
    }
    if (identity.program_id != requested_program_id) {
        return {CodeFsMountStatus::NativeOnly,
                CodeFsIdentityStatus::RequestedProgramMismatch,
                loose_scan, CodeFsViewResult::InvalidInput};
    }
    workspace->program_id = identity.program_id;

    size_t native_count = 0;
    const CodeFsScanResult native_scan = scanCodeFsDirectory(
        native_filesystem, "/", directory_methods,
        &workspace->directory_entry, workspace->native_files,
        CodeFsMaxFiles, &native_count);
    if (native_scan.status != CodeFsScanStatus::Success) {
        return {CodeFsMountStatus::NativeOnly, identity.status, native_scan,
                CodeFsViewResult::InvalidInput};
    }

    workspace->loose_count = loose_count;
    workspace->package_count = workspace->has_package ? package_count : 0;
    size_t loose_file_count = 0;
    size_t stub_count = 0;
    splitStubs(workspace, &loose_file_count, &stub_count);
    makePackageSpecs(workspace);
    makeSpecs(workspace->native_files, native_count, workspace->native_specs);
    const CodeFsViewSources sources = {
        workspace->native_specs, native_count,
        workspace->package_specs, workspace->package_count,
        workspace->has_package,
        workspace->loose_specs, loose_file_count,
        workspace->stub_names, stub_count,
        hasLoosePolicy(native_filesystem, sd_filesystem, file_methods,
                       workspace, loose_file_count),
    };
    size_t view_count = 0;
    const CodeFsViewResult view_result = buildCodeFsView(
        sources, workspace->view, CodeFsMaxFiles, &view_count);
    if (view_result != CodeFsViewResult::Success) {
        return {CodeFsMountStatus::NativeOnly, identity.status, native_scan,
                view_result};
    }

    // The module is for 64-bit code: a 32-bit game keeps its own modules.
    const bool module_added = module && identity.is_64bit &&
        addCodeFsModule(workspace->view, CodeFsMaxFiles, &view_count, module_size);
    if (module_added) {
        size_t index = 0;
        for (; AttachModulePath[index]; index++)
            workspace->module_path[index] = AttachModulePath[index];
        workspace->module_path[index] = '\0';
    } else if (!has_mods) {
        return {CodeFsMountStatus::NativeOnly, identity.status, native_scan,
                view_result};
    }

    workspace->native_count = native_count;
    workspace->view_count = view_count;
    return {CodeFsMountStatus::Ready, identity.status, native_scan,
            view_result};
}

} // namespace LayeredFs
