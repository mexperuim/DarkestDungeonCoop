#include "rtti.h"

#include <windows.h>
#include <algorithm>
#include <cstring>

#include "log.h"

namespace ddc {
namespace {

#pragma pack(push, 4)
struct RTTICompleteObjectLocator {
    uint32_t signature;       // 1 on x64
    uint32_t offset;          // offset of this vtable's subobject
    uint32_t cdOffset;
    uint32_t pTypeDescriptor; // RVA
    uint32_t pClassDescriptor;// RVA
    uint32_t pSelf;           // RVA of this structure (x64 only)
};
#pragma pack(pop)

struct Section {
    uintptr_t begin;
    uintptr_t end;
    char name[9];
};

bool ReadableRange(uintptr_t p, size_t len) {
    MEMORY_BASIC_INFORMATION mbi;
    if (!VirtualQuery(reinterpret_cast<void*>(p), &mbi, sizeof(mbi))) return false;
    if (mbi.State != MEM_COMMIT) return false;
    const DWORD bad = PAGE_NOACCESS | PAGE_GUARD;
    if (mbi.Protect & bad) return false;
    uintptr_t region_end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return p + len <= region_end;
}

} // namespace

std::string DemangleRttiName(const char* mangled) {
    if (!mangled) return {};
    std::string m(mangled);
    if (m.rfind(".?AV", 0) == 0 || m.rfind(".?AU", 0) == 0) m = m.substr(4);
    else return m;
    while (!m.empty() && m.back() == '@') m.pop_back();

    std::vector<std::string> parts;
    size_t start = 0;
    for (size_t i = 0; i <= m.size(); ++i) {
        if (i == m.size() || m[i] == '@') {
            if (i > start) parts.emplace_back(m.substr(start, i - start));
            start = i + 1;
        }
    }
    std::string out;
    for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
        if (!out.empty()) out += "::";
        out += *it;
    }
    return out;
}

bool RttiIndex::Build() {
    base_ = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (!base_) return false;

    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base_);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base_ + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    std::vector<Section> sections;
    Section text{};
    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        Section s{};
        memcpy(s.name, sec->Name, 8);
        s.name[8] = 0;
        s.begin = base_ + sec->VirtualAddress;
        s.end = s.begin + (std::max)(sec->Misc.VirtualSize, sec->SizeOfRawData);
        if (strcmp(s.name, ".text") == 0) text = s;
        if (strcmp(s.name, ".rdata") == 0 || strcmp(s.name, ".data") == 0) sections.push_back(s);
    }
    if (!text.begin || sections.empty()) return false;

    // Pass 1: collect complete object locators. A COL is self-referential on
    // x64 (pSelf == its own RVA), which makes it cheap to validate.
    std::unordered_map<uintptr_t, const RTTICompleteObjectLocator*> cols;
    for (const Section& s : sections) {
        for (uintptr_t p = s.begin; p + sizeof(RTTICompleteObjectLocator) <= s.end; p += 4) {
            auto* col = reinterpret_cast<const RTTICompleteObjectLocator*>(p);
            if (col->signature != 1) continue;
            if (base_ + col->pSelf != p) continue;
            uintptr_t td = base_ + col->pTypeDescriptor;
            if (!ReadableRange(td, 24)) continue;
            const char* name = reinterpret_cast<const char*>(td + 16);
            if (name[0] != '.' || name[1] != '?' || name[2] != 'A') continue;
            cols[p] = col;
        }
    }

    // Pass 2: a vtable is preceded by a pointer to its COL.
    for (const Section& s : sections) {
        for (uintptr_t p = s.begin; p + 8 <= s.end; p += 8) {
            uintptr_t q = *reinterpret_cast<uintptr_t*>(p);
            auto it = cols.find(q);
            if (it == cols.end()) continue;

            void** table = reinterpret_cast<void**>(p + 8);
            std::vector<void*> slots;
            for (uintptr_t r = p + 8; r + 8 <= s.end; r += 8) {
                uintptr_t fn = *reinterpret_cast<uintptr_t*>(r);
                if (fn < text.begin || fn >= text.end) break;
                slots.push_back(reinterpret_cast<void*>(fn));
            }
            if (slots.empty()) continue;

            const char* mangled =
                reinterpret_cast<const char*>(base_ + it->second->pTypeDescriptor + 16);
            std::string name = DemangleRttiName(mangled);
            ClassInfo& ci = classes_[name];
            if (ci.name.empty()) {
                ci.name = name;
                ci.mangled = mangled;
            }
            VTable vt;
            vt.table = table;
            vt.this_offset = it->second->offset;
            vt.slots = std::move(slots);
            ci.vtables.push_back(std::move(vt));
            ++vtable_count_;
        }
    }

    Logf("RTTI index: %zu classes, %zu vtables, module base %p",
         classes_.size(), vtable_count_, reinterpret_cast<void*>(base_));
    return !classes_.empty();
}

const ClassInfo* RttiIndex::Find(const std::string& name) const {
    auto it = classes_.find(name);
    return it == classes_.end() ? nullptr : &it->second;
}

const VTable* RttiIndex::PrimaryVTable(const std::string& name) const {
    const ClassInfo* ci = Find(name);
    if (!ci) return nullptr;
    for (const VTable& vt : ci->vtables) {
        if (vt.this_offset == 0) return &vt;
    }
    return ci->vtables.empty() ? nullptr : &ci->vtables.front();
}

std::vector<const ClassInfo*> RttiIndex::Search(const std::string& needle) const {
    std::vector<const ClassInfo*> out;
    for (const auto& kv : classes_) {
        if (kv.first.find(needle) != std::string::npos) out.push_back(&kv.second);
    }
    std::sort(out.begin(), out.end(),
              [](const ClassInfo* a, const ClassInfo* b) { return a->name < b->name; });
    return out;
}

} // namespace ddc
