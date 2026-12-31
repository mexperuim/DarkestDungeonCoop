#include "brain_cooldowns.h"

#include <windows.h>
#include <cstring>

#include "dd_offsets.h"
#include "log.h"
#include "resolve.h"

namespace ddc {
namespace {

// Actor+0x1330 is the head of an MSVC std::map<int,int>: node {left 0x00,
// parent 0x08, right 0x10, color 0x18, isnil 0x19, key 0x1C, value 0x20}. Read from
// the save writer (0x5FFF40: walks it into "skill_cooldown_keys"/"_values") and the
// loader (0x600230: `lea rcx,[actor+0x1330]; call 0x384B40; mov [rax],value`).
constexpr ptrdiff_t kActor_BrainCooldowns = 0x1330;
constexpr ptrdiff_t kNode_Left = 0x00, kNode_Parent = 0x08, kNode_Right = 0x10,
                    kNode_IsNil = 0x19, kNode_Key = 0x1C, kNode_Value = 0x20;

// map<int,int>::operator[](const int&) -> int&. The loader's own call.
constexpr ptrdiff_t kMapIntIntIndex = 0x384B40;
using MapIndexFn = int* (*)(void* map, const int* key);
MapIndexFn g_index = nullptr;
constexpr int kMaxEntries = 16;

template <typename T>
bool SafeRead(uintptr_t addr, T* out) {
    __try {
        *out = *reinterpret_cast<const T*>(addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool IsNil(uintptr_t node) {
    uint8_t nil = 1;
    return !node || !SafeRead(node + kNode_IsNil, &nil) || nil != 0;
}

// Only monsters have a brain. A hero keeps something else at +0x1330, and it was read as
// this table on every hero's turn: usually empty, but after a camp it is not (2026-12-30).
bool IsPartyHero(uintptr_t actor) {
    uintptr_t raid = 0, p = 0, end = 0, h = 0;
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (!SafeRead(base + off::kGlobal_Raid, &raid) || !raid || !SafeRead(raid + 0x08, &p) || !SafeRead(raid + 0x10, &end)) return false;
    for (int i = 0; i < 8 && p && p < end; ++i, p += 8) if (SafeRead(p, &h) && h == actor) return true;
    return false;
}

int* Index(uintptr_t map, int key) {
    __try {
        return g_index(reinterpret_cast<void*>(map), &key);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

} // namespace

bool InstallBrainCooldowns(const Resolver& res) {
    const uintptr_t fn = res.module_base() + kMapIntIntIndex;
    const uint8_t want[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18,
                            0x56, 0x41, 0x56, 0x41, 0x57};
    if (memcmp(reinterpret_cast<const void*>(fn), want, sizeof(want)) != 0) {
        Logf("brain cooldowns: the engine's map insert is not where this build keeps it -- "
             "a monster's ready-skill bonus turns may differ between games");
        return false;
    }
    g_index = reinterpret_cast<MapIndexFn>(fn);
    return true;
}

int ReadBrainCooldowns(uintptr_t actor, int32_t* keys, int32_t* vals, int max) {
    if (!actor || !keys || !vals || max <= 0 || IsPartyHero(actor)) return 0;
    uintptr_t head = 0, node = 0;
    if (!SafeRead(actor + kActor_BrainCooldowns, &head) || !head) return 0;
    if (!SafeRead(head + kNode_Left, &node)) return 0;   // leftmost
    int n = 0;
    for (int guard = 0; guard < 64 && n < max && !IsNil(node); ++guard) {
        if (!SafeRead(node + kNode_Key, &keys[n]) || !SafeRead(node + kNode_Value, &vals[n])) {
            break;
        }
        ++n;
        // In-order successor, exactly as the save writer steps.
        uintptr_t r = 0;
        if (!SafeRead(node + kNode_Right, &r)) break;
        if (!IsNil(r)) {
            node = r;
            uintptr_t l = 0;
            while (SafeRead(node + kNode_Left, &l) && !IsNil(l)) node = l;
        } else {
            uintptr_t p = 0;
            if (!SafeRead(node + kNode_Parent, &p)) break;
            uintptr_t pr = 0;
            while (!IsNil(p) && SafeRead(p + kNode_Right, &pr) && pr == node) {
                node = p;
                if (!SafeRead(node + kNode_Parent, &p)) { p = 0; break; }
            }
            node = p;
        }
    }
    return n;
}

int WriteBrainCooldowns(uintptr_t actor, const char* name, const int32_t* keys,
                        const int32_t* vals, int n) {
    if (!g_index || !actor || n <= 0 || IsPartyHero(actor)) return 0;
    int32_t hk[kMaxEntries] = {}, hv[kMaxEntries] = {};
    const int have = ReadBrainCooldowns(actor, hk, hv, kMaxEntries);
    int changed = 0;
    for (int i = 0; i < n; ++i) {
        int mine = 0;
        bool found = false;
        for (int j = 0; j < have; ++j) {
            if (hk[j] == keys[i]) { mine = hv[j]; found = true; break; }
        }
        if (found && mine == vals[i]) continue;
        if (!found && vals[i] == 0) continue;   // absent reads as ready; never add an entry the engine did not
        int* slot = Index(actor + kActor_BrainCooldowns, keys[i]);
        if (!slot) {
            Logf("brain cooldowns: could not set %s's skill %d -- its ready-skill turns "
                 "may differ from the commanding game's", name ? name : "?", keys[i]);
            continue;
        }
        __try {
            *slot = vals[i];
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            continue;
        }
        ++changed;
        LogV("brain cooldowns: %s's skill %d had %d round(s) left here, %d on the game that "
             "commands it -- now %d",
             name ? name : "?", keys[i], found ? mine : 0, vals[i], vals[i]);
    }
    return changed;
}

} // namespace ddc
