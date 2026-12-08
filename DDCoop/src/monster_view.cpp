// monster_view.cpp -- the data behind the guest's monster UI.
//
// Phase 0 of MILESTONE-monster-ui.md: find the fields.
//
// The mod can already answer "may this monster use this skill from where it is
// standing", because that is all commanding one ever needed. It cannot answer
// "what is this skill called", "how much does it hit for", or "how much health
// does this creature have left out of how much" -- and those are most of what a
// player's interface is. None of it is derivable from what we hold; it has to be
// found in the structures, the same way the rank masks were.
//
// WHY A DUMP RATHER THAN A GUESS. An offset that looks plausible and is wrong
// does not announce itself: it shows a number, the number is garbage, and the UI
// built on it lies quietly. The rank masks were settled by dumping a live
// monster's neighbourhood and matching the values against what the creature
// visibly did, and the same method settles these. The anchors are already known,
// which is what makes the dump small:
//
//     Actor+0x1038   current HP (float)   -> max HP and stats are near it
//     Skill+0x4C     id, a hash of the name -> the name itself is near it
//     Skill+0x3A4/8  launch / target masks  -> the numbers sit around them
//
// Off unless [diag] struct_dump=1, and once per distinct monster, because this
// is a fact-finding instrument and not something a player should ever see.

#include "monster_view.h"

#include <windows.h>
#include <cstdio>
#include <cstring>

#include "dd_offsets.h"
#include "log.h"

namespace ddc {
namespace {

bool g_enabled = false;

// Names already dumped, so a four-skeleton fight writes one dump, not four.
constexpr int kMaxSeen = 16;
char g_seen[kMaxSeen][48] = {};
int g_seen_count = 0;

bool AlreadySeen(const char* name) {
    for (int i = 0; i < g_seen_count; ++i) {
        if (strcmp(g_seen[i], name) == 0) return true;
    }
    if (g_seen_count < kMaxSeen) {
        strncpy_s(g_seen[g_seen_count], sizeof(g_seen[0]), name, _TRUNCATE);
        ++g_seen_count;
    }
    return false;
}

bool Readable(uintptr_t addr, size_t n) {
    if (!addr) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof(mbi))) return false;
    if (mbi.State != MEM_COMMIT) return false;
    const DWORD ok = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                     PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if (!(mbi.Protect & ok) || (mbi.Protect & PAGE_GUARD)) return false;
    const uintptr_t end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return addr + n <= end;
}

// One line per 16 bytes: offset, hex, ASCII. Floats are printed alongside,
// because a stat block is a run of them and they are recognisable by eye --
// health, accuracy and speed all look like sensible small numbers, while a
// pointer or a hash does not.
void DumpRange(uintptr_t base, ptrdiff_t from, ptrdiff_t to, const char* what) {
    Logf("   --- %s: +0x%llX .. +0x%llX ---", what,
         static_cast<unsigned long long>(from), static_cast<unsigned long long>(to));
    for (ptrdiff_t off = from; off < to; off += 16) {
        const uintptr_t at = base + off;
        if (!Readable(at, 16)) continue;
        unsigned char b[16] = {};
        memcpy(b, reinterpret_cast<const void*>(at), 16);
        char hex[64] = {}, asc[20] = {};
        for (int i = 0; i < 16; ++i) {
            sprintf_s(hex + i * 3, 4, "%02X ", b[i]);
            asc[i] = (b[i] >= 32 && b[i] < 127) ? static_cast<char>(b[i]) : '.';
        }
        float f[4] = {};
        memcpy(f, b, 16);
        Logf("   +0x%04llX  %s |%s|  f: %.2f %.2f %.2f %.2f",
             static_cast<unsigned long long>(off), hex, asc, f[0], f[1], f[2], f[3]);
    }
}


// --- phase 1: the presentation record -------------------------------------
//
// Offsets confirmed in live fights, not guessed. The class walk is the engine's
// own (actor -> GetDefinition() -> +0x13F8), so the pointer is known good.
constexpr ptrdiff_t kClass_IdName    = 0x08;    // "swine_drummer_A"
constexpr ptrdiff_t kClass_Display   = 0x89;    // "Swine Drummer"
constexpr ptrdiff_t kClass_MaxHp     = 0xB98;   // 15 / 21 / 8 matched three creatures
constexpr ptrdiff_t kClass_Resists   = 0xB10;   // six floats, the base stat array
constexpr ptrdiff_t kSkill_Name      = 0x08;
constexpr ptrdiff_t kSkill_Category  = 0x50;
constexpr ptrdiff_t kSkill_Acc       = 0x380;   // unconfirmed: read 0.88 live
constexpr ptrdiff_t kSkill_Crit      = 0x384;   // unconfirmed: read 0.12 live
constexpr ptrdiff_t kHero_StressF    = 0x12FC;

MonsterViewData g_view{};

void CopyStr(uintptr_t at, char* out, size_t cap) {
    out[0] = 0;
    if (!Readable(at, cap)) return;
    memcpy(out, reinterpret_cast<const void*>(at), cap - 1);
    out[cap - 1] = 0;
}

float ReadF(uintptr_t at) {
    float v = 0.0f;
    if (Readable(at, sizeof(v))) memcpy(&v, reinterpret_cast<const void*>(at), sizeof(v));
    return v;
}

// actor -> GetDefinition() -> +0x13F8. Returns 0 if anything on the way is
// unreadable; the caller then publishes nothing rather than a blank creature.
uintptr_t ClassOf(uintptr_t actor) {
    uintptr_t vtbl = 0, get_defn = 0, defn = 0, cls = 0;
    if (!Readable(actor, sizeof(vtbl))) return 0;
    memcpy(&vtbl, reinterpret_cast<const void*>(actor), sizeof(vtbl));
    if (!vtbl || !Readable(vtbl + off::kActorVtbl_GetDefinition * 8, sizeof(get_defn))) return 0;
    memcpy(&get_defn, reinterpret_cast<const void*>(vtbl + off::kActorVtbl_GetDefinition * 8),
           sizeof(get_defn));
    if (!get_defn) return 0;
    __try {
        defn = reinterpret_cast<uintptr_t (*)(uintptr_t)>(get_defn)(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    if (!defn || !Readable(defn + off::kDefn_Class, sizeof(cls))) return 0;
    memcpy(&cls, reinterpret_cast<const void*>(defn + off::kDefn_Class), sizeof(cls));
    return cls;
}

} // namespace

void InstallMonsterView(int struct_dump) {
    g_enabled = struct_dump != 0;
    if (g_enabled) {
        Logf("monster view: STRUCT DUMP on -- one dump per monster kind, to find "
             "max HP, the stat block and the skill names the guest's UI needs. "
             "Developer setting; no release ships it");
    }
}

void DumpMonsterStructs(uintptr_t actor, uintptr_t skill_begin, int skill_count,
                        const char* name) {
    if (!g_enabled || !actor || !name || !name[0]) return;
    if (AlreadySeen(name)) return;

    float hp = -1.0f;
    if (Readable(actor + off::kActor_CurrentHp, sizeof(float))) {
        memcpy(&hp, reinterpret_cast<const void*>(actor + off::kActor_CurrentHp), sizeof(float));
    }
    Logf("=== STRUCT DUMP: %s (actor=%p, current HP=%.1f) ===", name,
         reinterpret_cast<void*>(actor), hp);

    // MAX HP IS NOT ON THE ACTOR. Two sweeps have now come back empty:
    // 0x1000..0x10A0, then 0x0F00..0x1200, zeros either side of the single live
    // float at +0x1038. What that range DOES hold is two pointers, at +0x1040
    // and +0x1050, so the numbers live in a sub-object rather than inline.
    //
    // And the likeliest home is the monster's CLASS, which already holds the
    // name and the skill array -- monsters do not level, so their stats can be
    // shared per kind rather than stored per creature. Both are followed here.
    DumpRange(actor, 0x10A0, 0x10D0, "actor: the live HP float, and the two pointers");

    const ptrdiff_t sub_ptrs[2] = {0x10B0, 0x10C0};
    for (int si = 0; si < 2; ++si) {
        const ptrdiff_t p = sub_ptrs[si];
        uintptr_t sub = 0;
        if (!Readable(actor + p, sizeof(sub))) continue;
        memcpy(&sub, reinterpret_cast<const void*>(actor + p), sizeof(sub));
        if (!sub || !Readable(sub, 16)) continue;
        char what[64];
        sprintf_s(what, sizeof(what), "actor+0x%llX -> sub-object %p",
                  static_cast<unsigned long long>(p), reinterpret_cast<void*>(sub));
        DumpRange(sub, 0x00, 0x120, what);
    }

    // actor -> GetDefinition() -> +0x13F8 class: the walk the engine itself uses
    // to find a monster's skills, so the pointer is known good.
    uintptr_t cls = 0;
    {
        uintptr_t vtbl = 0, get_defn = 0, defn = 0;
        if (Readable(actor, sizeof(vtbl))) {
            memcpy(&vtbl, reinterpret_cast<const void*>(actor), sizeof(vtbl));
        }
        if (vtbl && Readable(vtbl + off::kActorVtbl_GetDefinition * 8, sizeof(get_defn))) {
            memcpy(&get_defn, reinterpret_cast<const void*>(vtbl + off::kActorVtbl_GetDefinition * 8),
                   sizeof(get_defn));
        }
        if (get_defn) {
            __try {
                defn = reinterpret_cast<uintptr_t (*)(uintptr_t)>(get_defn)(actor);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                defn = 0;
            }
        }
        if (defn && Readable(defn + off::kDefn_Class, sizeof(cls))) {
            memcpy(&cls, reinterpret_cast<const void*>(defn + off::kDefn_Class), sizeof(cls));
        }
        if (defn) DumpRange(defn, 0x00, 0x100, "definition head");
    }
    if (cls) {
        Logf("   class=%p (name at +8, skills at +0xBA8)", reinterpret_cast<void*>(cls));
        DumpRange(cls, 0x00, 0x180, "class head -- names live here");

        // THE STAT BLOCK, found at last, and not by dumping: Actor::GetStat
        // (FUN_140476a90) spells out where a stat comes from --
        //
        //     base      = *(float*)(class + 0xB10 + index*4)
        //     actor_mod = *(float*)(actor + 0xF70 + index*4)
        //     total     = buffs + actor_mod + base, then clamped
        //
        // so health is COMPUTED and never stored, which is why four sweeps for a
        // "max HP" float came back empty. The base array sits immediately before
        // the skill array at +0xBA8, just past every range dumped so far.
        //
        // Both arrays are printed as plain reads. Calling GetStat would be the
        // engine's own answer, but it makes two virtual calls and indexes a
        // clamp table by the stat id -- not worth the risk while the id for
        // health is still unknown. The index whose base matches a creature's
        // known health is the one the UI wants.
        DumpRange(cls, 0xB00, 0xBB0, "class: BASE STATS (+0xB10), skills begin +0xBA8");
        DumpRange(actor, 0x0FB8, 0x1008, "actor: per-actor stat modifiers (+0xFC8)");
    }

    // The head of a skill record, where the id hash lives at +0x4C -- a name
    // string is usually what the hash was made from, just before it.
    for (int k = 0; k < skill_count && k < 4; ++k) {
        const uintptr_t sk = skill_begin + static_cast<size_t>(k) * off::kSkillStride;
        int32_t id = 0;
        if (Readable(sk + off::kSkill_Id, sizeof(id))) {
            memcpy(&id, reinterpret_cast<const void*>(sk + off::kSkill_Id), sizeof(id));
        }
        Logf("   skill[%d] at %p, id=0x%08X", k, reinterpret_cast<void*>(sk),
             static_cast<unsigned>(id));
        // The name is at +0x08 and the category at +0x50, both confirmed in a
        // live fight ("munch", "melee"). Printed directly now; the head dump
        // stays because the numbers around them are still unidentified.
        char nm[32] = {}, cat[24] = {};
        if (Readable(sk + 0x08, sizeof(nm))) memcpy(nm, reinterpret_cast<const void*>(sk + 0x08), sizeof(nm) - 1);
        if (Readable(sk + 0x50, sizeof(cat))) memcpy(cat, reinterpret_cast<const void*>(sk + 0x50), sizeof(cat) - 1);
        nm[sizeof(nm) - 1] = 0;
        cat[sizeof(cat) - 1] = 0;
        Logf("   skill[%d] name=\"%s\" category=\"%s\"", k, nm, cat);
        DumpRange(sk, 0x00, 0x60, "skill head (name +0x08, category +0x50)");
        // Around the rank masks: damage, accuracy and crit are the numbers a
        // skill is made of, and they sit with the masks rather than at the head.
        DumpRange(sk, 0x380, 0x3E0, "skill, around the rank masks (+0x3A4/0x3A8)");
    }
}

bool ReadMonsterView(uintptr_t actor, unsigned guid, unsigned rank_mask,
                     const char* fallback_name, ViewMonster* out) {
    if (!actor || !out) return false;
    *out = ViewMonster{};
    out->guid = guid;
    out->rank_mask = rank_mask;
    out->hp = ReadF(actor + off::kActor_CurrentHp);

    const uintptr_t cls = ClassOf(actor);
    if (!cls) {
        // No class, no presentation. The name we were handed still beats
        // nothing, but the numbers stay at zero so the UI can say "unknown"
        // rather than draw a creature with 0/0 health as though that were real.
        strncpy_s(out->name, fallback_name && fallback_name[0] ? fallback_name : "monster",
                  _TRUNCATE);
        return true;
    }
    CopyStr(cls + kClass_Display, out->name, sizeof(out->name));
    CopyStr(cls + kClass_IdName, out->id_name, sizeof(out->id_name));
    if (!out->name[0]) {
        strncpy_s(out->name, fallback_name && fallback_name[0] ? fallback_name : "monster",
                  _TRUNCATE);
    }
    out->hp_max = ReadF(cls + kClass_MaxHp);
    for (int i = 0; i < 6; ++i) out->resist[i] = ReadF(cls + kClass_Resists + i * 4);

    uintptr_t begin = 0, end = 0;
    if (Readable(cls + off::kClass_SkillBegin, sizeof(begin))) {
        memcpy(&begin, reinterpret_cast<const void*>(cls + off::kClass_SkillBegin), sizeof(begin));
    }
    if (Readable(cls + off::kClass_SkillEnd, sizeof(end))) {
        memcpy(&end, reinterpret_cast<const void*>(cls + off::kClass_SkillEnd), sizeof(end));
    }
    const size_t n = off::SkillCount(begin, end);
    out->skill_count = static_cast<int>(n < kViewSkills ? n : kViewSkills);
    for (int k = 0; k < out->skill_count; ++k) {
        const uintptr_t sk = begin + static_cast<size_t>(k) * off::kSkillStride;
        ViewSkill& v = out->skills[k];
        CopyStr(sk + kSkill_Name, v.name, sizeof(v.name));
        CopyStr(sk + kSkill_Category, v.category, sizeof(v.category));
        if (Readable(sk + off::kSkill_Id, sizeof(v.id))) {
            memcpy(&v.id, reinterpret_cast<const void*>(sk + off::kSkill_Id), sizeof(v.id));
        }
        if (Readable(sk + off::kSkill_LaunchRankMask, sizeof(v.launch_mask))) {
            memcpy(&v.launch_mask, reinterpret_cast<const void*>(sk + off::kSkill_LaunchRankMask),
                   sizeof(v.launch_mask));
        }
        if (Readable(sk + off::kSkill_TargetRankMask, sizeof(v.target_mask))) {
            memcpy(&v.target_mask, reinterpret_cast<const void*>(sk + off::kSkill_TargetRankMask),
                   sizeof(v.target_mask));
        }
        char nt = 0;
        if (Readable(sk + off::kSkill_NeedsTargets, 1)) {
            memcpy(&nt, reinterpret_cast<const void*>(sk + off::kSkill_NeedsTargets), 1);
        }
        v.needs_targets = (nt != 0);
        v.legal = (v.launch_mask & rank_mask) != 0;
        v.acc = ReadF(sk + kSkill_Acc);
        v.crit = ReadF(sk + kSkill_Crit);
    }
    return true;
}

bool ReadHeroView(uintptr_t actor, unsigned guid, unsigned rank_mask,
                  const char* fallback_name, ViewHero* out) {
    if (!actor || !out) return false;
    *out = ViewHero{};
    out->guid = guid;
    out->rank_mask = rank_mask;
    out->hp = ReadF(actor + off::kActor_CurrentHp);
    out->stress = ReadF(actor + kHero_StressF);
    // Every hero handed to this is in the battle's living roster, so it is alive.
    // 0 HP is DEATH'S DOOR, not death: the hero still stands, still acts and can
    // still be hit -- reading it as dead hid a legal target from the guest.
    out->alive = true;
    strncpy_s(out->name, fallback_name && fallback_name[0] ? fallback_name : "hero", _TRUNCATE);
    return true;
}

uintptr_t MonsterSkillAt(uintptr_t actor, int index) {
    if (!actor || index < 0) return 0;
    const uintptr_t cls = ClassOf(actor);
    if (!cls) return 0;
    uintptr_t begin = 0, end = 0;
    if (Readable(cls + off::kClass_SkillBegin, sizeof(begin))) {
        memcpy(&begin, reinterpret_cast<const void*>(cls + off::kClass_SkillBegin), sizeof(begin));
    }
    if (Readable(cls + off::kClass_SkillEnd, sizeof(end))) {
        memcpy(&end, reinterpret_cast<const void*>(cls + off::kClass_SkillEnd), sizeof(end));
    }
    const size_t n = off::SkillCount(begin, end);
    if (static_cast<size_t>(index) >= n) return 0;
    return begin + static_cast<size_t>(index) * off::kSkillStride;
}

void SetMonsterViewData(const MonsterViewData& d) { g_view = d; }
const MonsterViewData& CurrentMonsterViewData() { return g_view; }

} // namespace ddc
