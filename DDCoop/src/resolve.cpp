#include "resolve.h"

#include <windows.h>
#include <cstring>

#include "log.h"

namespace ddc {
namespace {

// Instructions that take a RIP-relative memory operand and that MSVC actually
// emits for "address of a string literal". Each entry is the opcode prefix and
// the offset from the instruction start to the 4-byte displacement.
struct RipForm {
    const uint8_t bytes[3];
    size_t len;
    size_t disp_at;
};

// 48 8D 0D  lea rcx,[rip+d]     48 8D 15  lea rdx,[rip+d]
// 48 8D 05  lea rax,[rip+d]     4C 8D 05  lea r8, [rip+d]
// 4C 8D 0D  lea r9, [rip+d]     48 8D 3D  lea rdi,[rip+d]
// 48 8D 35  lea rsi,[rip+d]     48 8B 05  mov rax,[rip+d]
constexpr RipForm kForms[] = {
    {{0x48, 0x8D, 0x0D}, 3, 3},
    {{0x48, 0x8D, 0x15}, 3, 3},
    {{0x48, 0x8D, 0x05}, 3, 3},
    {{0x4C, 0x8D, 0x05}, 3, 3},
    {{0x4C, 0x8D, 0x0D}, 3, 3},
    {{0x48, 0x8D, 0x3D}, 3, 3},
    {{0x48, 0x8D, 0x35}, 3, 3},
    {{0x48, 0x8B, 0x05}, 3, 3},
};

} // namespace

bool Resolver::Init() {
    base_ = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (!base_) return false;

    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base_);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base_ + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        char name[9] = {};
        memcpy(name, sec->Name, 8);
        Range r{base_ + sec->VirtualAddress,
                base_ + sec->VirtualAddress +
                    (sec->Misc.VirtualSize > sec->SizeOfRawData ? sec->Misc.VirtualSize
                                                                : sec->SizeOfRawData)};
        if (strcmp(name, ".text") == 0) text_ = r;
        else if (strcmp(name, ".pdata") == 0) pdata_ = r;
        else if (strcmp(name, ".rdata") == 0 || strcmp(name, ".data") == 0) data_.push_back(r);
    }

    if (!text_.begin || data_.empty()) return false;
    Logf("resolver: .text %p-%p  .pdata %p-%p  (%zu data sections)",
         reinterpret_cast<void*>(text_.begin), reinterpret_cast<void*>(text_.end),
         reinterpret_cast<void*>(pdata_.begin), reinterpret_cast<void*>(pdata_.end),
         data_.size());
    return true;
}

uintptr_t Resolver::FindString(const char* text) const {
    if (!text || !*text) return 0;
    const size_t n = strlen(text);
    for (const Range& r : data_) {
        for (uintptr_t p = r.begin; p + n + 1 <= r.end; ++p) {
            if (memcmp(reinterpret_cast<const void*>(p), text, n) == 0 &&
                *reinterpret_cast<const char*>(p + n) == '\0') {
                return p;
            }
        }
    }
    return 0;
}

std::vector<uintptr_t> Resolver::FindRefsTo(uintptr_t target, size_t limit) const {
    std::vector<uintptr_t> out;
    if (!target) return out;

    for (uintptr_t p = text_.begin; p + 8 < text_.end; ++p) {
        const uint8_t* b = reinterpret_cast<const uint8_t*>(p);
        for (const RipForm& f : kForms) {
            if (b[0] != f.bytes[0] || b[1] != f.bytes[1] || b[2] != f.bytes[2]) continue;
            const int32_t disp = *reinterpret_cast<const int32_t*>(p + f.disp_at);
            // RIP points just past the instruction: 3 opcode bytes + 4 displacement.
            const uintptr_t rip = p + f.disp_at + 4;
            if (rip + disp == target) {
                out.push_back(p);
                if (out.size() >= limit) return out;
            }
            break;
        }
    }
    return out;
}

uintptr_t Resolver::FindPointerTo(uintptr_t target) const {
    if (!target) return 0;
    for (const Range& r : data_) {
        for (uintptr_t p = r.begin; p + 8 <= r.end; p += 8) {
            if (*reinterpret_cast<uintptr_t*>(p) == target) return p;
        }
    }
    return 0;
}

bool Resolver::FunctionRange(uintptr_t addr, uintptr_t* begin, uintptr_t* end) const {
    const uintptr_t start = FunctionContaining(addr);
    if (!start || !pdata_.begin) return false;

    auto* table = reinterpret_cast<const RUNTIME_FUNCTION*>(pdata_.begin);
    const size_t count = (pdata_.end - pdata_.begin) / sizeof(RUNTIME_FUNCTION);
    const uint32_t rva = static_cast<uint32_t>(start - base_);
    for (size_t i = 0; i < count; ++i) {
        if (table[i].BeginAddress != rva) continue;
        if (begin) *begin = base_ + table[i].BeginAddress;
        if (end)   *end   = base_ + table[i].EndAddress;
        return true;
    }
    return false;
}

bool Resolver::CallsDirectly(uintptr_t caller, uintptr_t callee) const {
    uintptr_t begin = 0, end = 0;
    if (!FunctionRange(caller, &begin, &end)) return false;
    if (end <= begin || (end - begin) > 0x20000) return false;

    // E8 rel32: the displacement is relative to the END of the instruction.
    for (uintptr_t p = begin; p + 5 <= end; ++p) {
        if (*reinterpret_cast<const uint8_t*>(p) != 0xE8) continue;
        const int32_t disp = *reinterpret_cast<const int32_t*>(p + 1);
        if (p + 5 + static_cast<intptr_t>(disp) == callee) return true;
    }
    return false;
}

bool Resolver::ReferencesAddress(uintptr_t fn, uintptr_t target) const {
    uintptr_t begin = 0, end = 0;
    if (!FunctionRange(fn, &begin, &end)) return false;
    if (end <= begin || (end - begin) > 0x20000) return false;

    // 48/4C 8D /r with mod=00 rm=101 is lea r64, [rip+disp32].
    for (uintptr_t p = begin; p + 7 <= end; ++p) {
        const uint8_t b0 = *reinterpret_cast<const uint8_t*>(p);
        if (b0 != 0x48 && b0 != 0x4C) continue;
        if (*reinterpret_cast<const uint8_t*>(p + 1) != 0x8D) continue;
        if ((*reinterpret_cast<const uint8_t*>(p + 2) & 0xC7) != 0x05) continue;
        const int32_t disp = *reinterpret_cast<const int32_t*>(p + 3);
        if (p + 7 + static_cast<intptr_t>(disp) == target) return true;
    }
    return false;
}

size_t Resolver::FunctionsReferencing(uintptr_t target, uintptr_t* out, size_t max) const {
    if (!out || !max || !text_.begin) return 0;
    size_t n = 0;
    for (uintptr_t p = text_.begin; p + 7 <= text_.end; ++p) {
        const uint8_t b0 = *reinterpret_cast<const uint8_t*>(p);
        if (b0 != 0x48 && b0 != 0x4C) continue;
        if (*reinterpret_cast<const uint8_t*>(p + 1) != 0x8D) continue;
        if ((*reinterpret_cast<const uint8_t*>(p + 2) & 0xC7) != 0x05) continue;
        const int32_t disp = *reinterpret_cast<const int32_t*>(p + 3);
        if (p + 7 + static_cast<intptr_t>(disp) != target) continue;

        const uintptr_t f = FunctionContaining(p);
        if (!f) continue;
        bool seen = false;
        for (size_t i = 0; i < n; ++i) if (out[i] == f) seen = true;
        if (!seen && n < max) out[n++] = f;
    }
    return n;
}

uintptr_t Resolver::FunctionContaining(uintptr_t addr) const {
    if (!pdata_.begin || addr < text_.begin || addr >= text_.end) return 0;

    // .pdata is a sorted array of RUNTIME_FUNCTION { BeginAddress, EndAddress,
    // UnwindData } RVAs, so a binary search finds the covering entry exactly.
    auto* table = reinterpret_cast<const RUNTIME_FUNCTION*>(pdata_.begin);
    const size_t count = (pdata_.end - pdata_.begin) / sizeof(RUNTIME_FUNCTION);
    const uint32_t rva = static_cast<uint32_t>(addr - base_);

    const RUNTIME_FUNCTION* entry = nullptr;
    size_t lo = 0, hi = count;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2;
        if (rva < table[mid].BeginAddress) hi = mid;
        else if (rva >= table[mid].EndAddress) lo = mid + 1;
        else { entry = &table[mid]; break; }
    }
    if (!entry) return 0;

    // A covering entry is not necessarily the function's ENTRY POINT. MSVC
    // splits functions into chunks, each with its own .pdata entry, and the
    // non-primary chunks carry UNW_FLAG_CHAININFO with a chained
    // RUNTIME_FUNCTION pointing at the parent. Hooking a chunk start writes a
    // jump into the middle of a function and corrupts it -- which is exactly
    // what happened when the assert handler's chunk at 0x23571E was hooked
    // instead of its real entry at 0x2354C0.
    for (int guard = 0; guard < 16; ++guard) {
        const uintptr_t ui = base_ + entry->UnwindData;
        if (IsBadReadPtr(reinterpret_cast<void*>(ui), 4)) break;
        const uint8_t flags = static_cast<uint8_t>(*reinterpret_cast<uint8_t*>(ui) >> 3);
        if (!(flags & 0x4)) break;   // UNW_FLAG_CHAININFO

        const uint8_t codes = *reinterpret_cast<uint8_t*>(ui + 2);
        const uintptr_t chained = ui + 4 + 2 * ((codes + 1) & ~1);
        if (IsBadReadPtr(reinterpret_cast<void*>(chained), sizeof(RUNTIME_FUNCTION))) break;
        entry = reinterpret_cast<const RUNTIME_FUNCTION*>(chained);
    }
    return base_ + entry->BeginAddress;
}

uintptr_t Resolver::ResolveByStringAnchor(const char* text, size_t which) const {
    const uintptr_t s = FindString(text);
    if (!s) {
        Logf("resolve: string not found: \"%s\"", text);
        return 0;
    }
    const std::vector<uintptr_t> refs = FindRefsTo(s);
    if (refs.empty()) {
        Logf("resolve: \"%s\" at %p has no code references", text, reinterpret_cast<void*>(s));
        return 0;
    }

    // Several references can land in one function; collect distinct functions.
    std::vector<uintptr_t> funcs;
    for (uintptr_t r : refs) {
        const uintptr_t f = FunctionContaining(r);
        if (!f) continue;
        bool seen = false;
        for (uintptr_t g : funcs) {
            if (g == f) { seen = true; break; }
        }
        if (!seen) funcs.push_back(f);
    }

    Logf("resolve: \"%s\" -> string %p, %zu ref(s), %zu function(s)",
         text, reinterpret_cast<void*>(s), refs.size(), funcs.size());
    for (size_t i = 0; i < funcs.size(); ++i) {
        Logf("           [%zu] func rva=0x%llX", i,
             static_cast<unsigned long long>(funcs[i] - base_));
    }
    return which < funcs.size() ? funcs[which] : 0;
}

} // namespace ddc
