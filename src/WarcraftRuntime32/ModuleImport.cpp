#include "ModuleImport.h"

#include <cstring>

namespace Audastra::Runtime32 {

void* ReplaceImport(HMODULE module, const char* library, const char* function, void* replacement) {
    auto* image = reinterpret_cast<BYTE*>(module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(image);
    SetLastError(ERROR_BAD_EXE_FORMAT);
    if (!image || dos->e_magic != IMAGE_DOS_SIGNATURE) return nullptr;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS32*>(image + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_I386) return nullptr;
    const auto imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!imports.VirtualAddress || imports.VirtualAddress >= nt->OptionalHeader.SizeOfImage) return nullptr;
    const bool ordinal = IS_INTRESOURCE(function);
    void* original = nullptr;
    const auto* descriptor = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(image + imports.VirtualAddress);
    for (unsigned libraries = 0; descriptor->Name && libraries < 256; ++descriptor, ++libraries) {
        if (!descriptor->OriginalFirstThunk || !descriptor->FirstThunk) continue;
        if (library && _stricmp(reinterpret_cast<const char*>(image + descriptor->Name), library) != 0) continue;
        const auto* names = reinterpret_cast<const IMAGE_THUNK_DATA32*>(image + descriptor->OriginalFirstThunk);
        auto* addresses = reinterpret_cast<IMAGE_THUNK_DATA32*>(image + descriptor->FirstThunk);
        for (unsigned entries = 0; names->u1.AddressOfData && entries < 8192; ++names, ++addresses, ++entries) {
            if (IMAGE_SNAP_BY_ORDINAL32(names->u1.Ordinal)) {
                if (!ordinal || IMAGE_ORDINAL32(names->u1.Ordinal) != LOWORD(reinterpret_cast<ULONG_PTR>(function))) continue;
            } else if (ordinal || std::strcmp(reinterpret_cast<const char*>(
                reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(image + names->u1.AddressOfData)->Name), function) != 0) continue;
            if (!original) original = reinterpret_cast<void*>(static_cast<ULONG_PTR>(addresses->u1.Function));
            if (replacement) { // 同一个函数可能经两个库名各导入一次，都换
                DWORD protection = 0, ignored = 0;
                if (!VirtualProtect(&addresses->u1.Function, sizeof(DWORD), PAGE_READWRITE, &protection)) return nullptr;
                InterlockedExchange(reinterpret_cast<volatile LONG*>(&addresses->u1.Function), reinterpret_cast<LONG>(replacement));
                if (!VirtualProtect(&addresses->u1.Function, sizeof(DWORD), protection, &ignored)) return nullptr;
            }
        }
    }
    SetLastError(original ? NO_ERROR : ERROR_PROC_NOT_FOUND);
    return original;
}

} // namespace Audastra::Runtime32
