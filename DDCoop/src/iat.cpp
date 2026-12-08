// iat.cpp -- import redirection, shared by every DllMain-time hook.
//
// Was copy-pasted into instance_bypass.cpp and then again into input_gate.cpp
// before a third user made the duplication obvious. One copy, three callers.

#include "iat.h"

#include <cstring>

namespace ddc {

void* PatchIat(HMODULE module, const char* dll, const char* func, void* replacement) {
    auto* base = reinterpret_cast<BYTE*>(module);
    if (!base) return nullptr;
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return nullptr;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return nullptr;

    const auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!dir.VirtualAddress) return nullptr;

    auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base + dir.VirtualAddress);
    for (; desc->Name; ++desc) {
        const char* mod = reinterpret_cast<const char*>(base + desc->Name);
        if (_stricmp(mod, dll) != 0) continue;

        // OriginalFirstThunk holds the names; FirstThunk holds the addresses the
        // loader resolved. Walking them in step is what lets a function be found
        // by name after binding.
        auto* orig = reinterpret_cast<IMAGE_THUNK_DATA*>(
            base + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
        auto* iat = reinterpret_cast<IMAGE_THUNK_DATA*>(base + desc->FirstThunk);

        for (; orig->u1.AddressOfData; ++orig, ++iat) {
            if (IMAGE_SNAP_BY_ORDINAL(orig->u1.Ordinal)) continue;   // no name to match
            auto* imp = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(base + orig->u1.AddressOfData);
            if (strcmp(imp->Name, func) != 0) continue;

            DWORD old = 0;
            if (!VirtualProtect(&iat->u1.Function, sizeof(void*), PAGE_READWRITE, &old)) {
                return nullptr;
            }
            void* prev = reinterpret_cast<void*>(iat->u1.Function);
            iat->u1.Function = reinterpret_cast<ULONGLONG>(replacement);
            VirtualProtect(&iat->u1.Function, sizeof(void*), old, &old);
            return prev;
        }
    }
    return nullptr;
}

void* PatchExeIat(const char* dll, const char* func, void* replacement) {
    return PatchIat(GetModuleHandleA(nullptr), dll, func, replacement);
}

} // namespace ddc
