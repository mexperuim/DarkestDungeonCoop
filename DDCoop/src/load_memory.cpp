// load_memory.cpp -- a player who loads the host's save gets back what the save leaves out.
//
// WHY. The game keeps two things about a hero in memory only, and both count in a fight:
//   * the skill the hero used last (Actor+0x8E0). The bonuses that belong to a skill (Smite's damage
//     against the unholy) stay on the hero after the turn. At the hero's next turn the engine takes
//     them off and puts them on again FROM THAT SKILL, so without it they are gone.
//   * the kind of each stress-over-time buff. It picks the stress modifiers; a loaded one is of kind 0
//     and hurts by another amount (seen: 3 stress instead of 4).
// A player who loads into a running fight was therefore a little different from everyone else.
//
// HOW. The host notes both at the moment the engine saves the fight (bs_save), and sends the note with
// the save. The guest puts them in at the first step of the fight it loads, before the engine runs it:
// the same values the host's engine wrote. A save sent outside a fight brings them as they are then,
// for the next fight.

#include "load_memory.h"

#include <windows.h>

#include "battle_probe.h"
#include "controller.h"
#include "dd_offsets.h"
#include "guid_map.h"
#include "log.h"
#include "mem.h"
#include "net.h"

namespace ddc {
namespace {

LoadMemoryMsg g_at_save = {};      // host: as of the save of the fight now running
bool g_have_at_save = false;
LoadMemoryMsg g_got = {};          // guest: came with the last save, not put in yet
bool g_have_got = false;
bool g_fight_began = false;

int Party(uintptr_t (&hero)[4]) {
    uintptr_t raid = 0, p = 0, end = 0;
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr));
    if (!SafeRead(base + off::kGlobal_Raid, &raid) || !raid || !SafeRead(raid + off::kRaid_PartyBegin, &p) ||
        !SafeRead(raid + off::kRaid_PartyEnd, &end)) return 0;
    int n = 0;
    for (; p && p < end && n < 4; p += 8) if (SafeRead(p, &hero[n]) && hero[n]) ++n;
    return n;
}

// Calls f(address of the kind, its place) for each stress-over-time buff; returns how many there are.
template <typename F> uint32_t EachStressKind(uintptr_t actor, F f) {
    uintptr_t b = 0, end = 0;
    uint32_t n = 0;
    if (!SafeRead(actor + off::kActor_Buffs, &b) || !SafeRead(actor + off::kActor_Buffs + 8, &end)) return 0;
    for (int i = 0; b && b + off::kBuff_Stride <= end && i < 512; b += off::kBuff_Stride, ++i) {
        int32_t type = 0;
        if (SafeRead(b + off::kBuff_StatType, &type) && type == off::kStat_StressOverTime) f(b + off::kBuff_StressKind, n++);
    }
    return n;
}

LoadMemoryMsg Note() {
    LoadMemoryMsg m{};
    uintptr_t hero[4] = {};
    const int n = Party(hero);
    for (int i = 0; i < n; ++i) {
        LoadMemoryMsg::Hero& h = m.hero[i];
        h.guid = ToWireGuid(ActorGuid(hero[i]));
        uintptr_t skill = 0;
        if (SafeRead(hero[i] + off::kActor_ParkedSkill, &skill) && skill) SafeRead(skill + off::kSkill_Id, &h.last_skill);
        h.stress_count = EachStressKind(hero[i], [&](uintptr_t at, uint32_t k) {
            if (k < kLoadStressKinds) SafeRead(at, &h.stress_kind[k]);
        });
    }
    return m;
}

template <typename T> bool Put(uintptr_t at, T v) {
    __try {
        *reinterpret_cast<volatile T*>(at) = v;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

} // namespace

void LoadMemoryOnSave() {
    if (CurrentRole() != Role::Host) return;
    g_at_save = Note();
    g_have_at_save = true;
}

void LoadMemoryWithSave() {
    if (CurrentRole() != Role::Host) return;
    SendLoadMemory(BattleIsLive() && g_have_at_save ? g_at_save : Note());
}

void OnPeerLoadMemory(const LoadMemoryMsg& m) {
    if (CurrentRole() != Role::Guest) return;
    g_got = m;
    g_have_got = true;
}

void LoadMemoryOnFightBegins() {
    g_have_at_save = false;
    g_fight_began = true;
}

void LoadMemoryOnFightStep() {
    if (!g_fight_began) return;
    g_fight_began = false;
    if (!g_have_got || CurrentRole() != Role::Guest) return;
    g_have_got = false;
    uintptr_t hero[4] = {};
    const int n = Party(hero);
    int skills = 0, kinds = 0;
    for (int i = 0; i < n; ++i) {
        const uint32_t guid = ToWireGuid(ActorGuid(hero[i]));
        for (const LoadMemoryMsg::Hero& h : g_got.hero) {
            if (!h.guid || h.guid != guid) continue;
            uintptr_t now = 0;
            if (h.last_skill && SafeRead(hero[i] + off::kActor_ParkedSkill, &now) && !now) {
                const uintptr_t skill = HeroSkillById(hero[i], h.last_skill);
                if (skill && Put(hero[i] + off::kActor_ParkedSkill, skill)) ++skills;
            }
            if (EachStressKind(hero[i], [](uintptr_t, uint32_t) {}) != h.stress_count) break;
            EachStressKind(hero[i], [&](uintptr_t at, uint32_t k) {
                if (k < kLoadStressKinds && h.stress_kind[k] && Put(at, h.stress_kind[k])) ++kinds;
            });
            break;
        }
    }
    LogV("load memory: put back what the save leaves out -- the last skill of %d hero(es), the kind of %d "
         "stress-over-time effect(s)", skills, kinds);
}

} // namespace ddc
