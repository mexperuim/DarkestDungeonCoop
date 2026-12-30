// Which combat skills each party hero has equipped -- watched on every game.
//
// WHY (2026-12-29). In the
// dungeon, outside a fight, a player can change which 4 of a hero's 7 combat skills
// are equipped (the character sheet). Nothing in the mod sends that change, so the
// suspicion is that only the game where it was made knows it, and the next fight
// offers different skills on different games.
//
// FOUND TRUE (qt skill_swap, 2026-12-29): after the host swapped Reynauld's skills,
// the host had slots 1,2,6,3 and both guests still 0,1,2,6, into the fight.
//
// What this does:
//  - every game, in the raid: each party hero's equipped skill slots, logged when
//    first seen and on every change ("skills: Reynauld has equipped slots ...");
//  - THE FIX: the host sends a change made outside a fight (SkillSelect, protocol 63);
//    each guest applies it outside a fight through the same toggle, removals first
//    (the 4-skill limit), and logs whether it now matches;
//  - [diag] test_skill_swap=1 (the host, tests only): once, outside a fight, the lead
//    hero swaps one equipped skill for one it does not have equipped, through the
//    game's own toggle -- what a click on the character sheet does.
//
// Engine facts (build 6AE4C882, found 2026-12-29 in Ghidra project DD1_6AE4C882):
//  - Hero+0x13C8 / +0x13D0: vector<uint32> of the equipped skill SLOT numbers
//    (written to the save as "selected_combat_skills", FUN_1405d1ad0).
//  - Hero+0x1320 -> +0xBD0: the class's skill slots, 0x18 each; slot[0] -> the
//    first upgrade level's Skill, whose id is a std::string at +0x8 (as the save writes it).
//  - FUN_1405d4f70(hero, slot) -> bool: the toggle. Removes the slot if equipped,
//    else adds it if FUN_1405d43e0 allows (the 4-skill limit), and resets
//    Hero+0x1418 to -1. Returns 1 when it changed something.
#include "skill_select.h"

#include <windows.h>
#include <cstdio>
#include <cstring>

#include "battle_probe.h"
#include "controller.h"
#include "dd_offsets.h"
#include "game_state.h"
#include "ini_gate.h"
#include "log.h"
#include "net.h"

namespace ddc {
namespace {

constexpr ptrdiff_t kRaid_PartyBegin = 0x08;
constexpr ptrdiff_t kRaid_PartyEnd   = 0x10;
constexpr ptrdiff_t kHero_Selected   = 0x13C8;   // vector<uint32> begin; end at +8
constexpr ptrdiff_t kHero_ToggleSkill = 0x5D4F70;
constexpr int kMaxHeroes = 4;
constexpr int kMaxSlots = 16;

using ToggleFn = unsigned long long(__fastcall*)(uintptr_t hero, unsigned slot);

uintptr_t g_base = 0;

bool Read(uintptr_t at, void* out, size_t n) {
    __try {
        memcpy(out, reinterpret_cast<const void*>(at), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int Party(uintptr_t* out) {
    uintptr_t raid = 0, b = 0, e = 0;
    if (!Read(g_base + off::kGlobal_Raid, &raid, 8) || !raid) return 0;
    if (!Read(raid + kRaid_PartyBegin, &b, 8) || !Read(raid + kRaid_PartyEnd, &e, 8) || !b ||
        e < b) return 0;
    int n = 0;
    for (uintptr_t p = b; p < e && n < kMaxHeroes; p += 8) {
        uintptr_t h = 0;
        if (Read(p, &h, 8) && h) out[n++] = h;
    }
    return n;
}

// The equipped slots, in the game's order. -1 when the vector cannot be read.
int Selected(uintptr_t hero, unsigned* out) {
    uintptr_t b = 0, e = 0;
    if (!Read(hero + kHero_Selected, &b, 8) || !Read(hero + kHero_Selected + 8, &e, 8)) return -1;
    if (b == e) return 0;
    if (!b || e < b || (e - b) / 4 > kMaxSlots) return -1;
    const int n = static_cast<int>((e - b) / 4);
    return Read(b, out, n * 4) ? n : -1;
}

unsigned SlotCount(uintptr_t hero) {
    uintptr_t outer = 0, sb = 0, se = 0;
    if (!Read(hero + off::kActor_HeroSkillOuter, &outer, 8) || !outer) return 0;
    if (!Read(outer + off::kHeroOuter_SlotsBegin, &sb, 8) ||
        !Read(outer + off::kHeroOuter_SlotsEnd, &se, 8) || !sb || se <= sb) return 0;
    const size_t n = (se - sb) / off::kHeroSlotStride;
    return n > kMaxSlots ? kMaxSlots : static_cast<unsigned>(n);
}

void Describe(const unsigned* sel, int n, char* out, size_t cap) {
    out[0] = 0;
    for (int i = 0; i < n; ++i) {
        char part[16] = {};
        sprintf_s(part, "%s%u", i ? "," : "", sel[i]);
        strcat_s(out, cap, part);
    }
}

struct Seen {
    uintptr_t hero = 0;
    int n = -2;
    unsigned sel[kMaxSlots] = {};
};
Seen g_seen[kMaxHeroes];

void Watch() {
    uintptr_t party[kMaxHeroes] = {};
    const int n = Party(party);
    for (int i = 0; i < n; ++i) {
        unsigned sel[kMaxSlots] = {};
        const int k = Selected(party[i], sel);
        if (k < 0) continue;
        Seen& s = g_seen[i];
        if (s.hero == party[i] && s.n == k && memcmp(s.sel, sel, k * 4) == 0) continue;
        const bool first = s.hero != party[i];
        s.hero = party[i];
        s.n = k;
        memcpy(s.sel, sel, sizeof(sel));
        char who[48] = {}, list[80] = {};
        ActorName(party[i], who, sizeof(who));
        Describe(sel, k, list, sizeof(list));
        Logf("skills: %s %s slots %s", who[0] ? who : "?",
             first ? "has equipped" : "NOW has equipped", list);
        // A change the host made outside a fight goes to every guest.
        if (!first && CurrentRole() == Role::Host && !BattleIsLive() && k <= 8) {
            SkillSelectMsg m{};
            m.guid = ActorGuid(party[i]);
            m.count = static_cast<uint8_t>(k);
            for (int j = 0; j < k; ++j) m.slots[j] = static_cast<uint8_t>(sel[j]);
            if (m.guid) {
                SendSkillSelect(m);
                Logf("skills: sent %s's new skills to the other players", who[0] ? who : "?");
            }
        }
    }
}

// THE GUEST'S SIDE: the latest skills the host sent per hero, applied outside a fight.
struct Pending {
    unsigned guid = 0;
    int n = 0;
    unsigned slots[8] = {};
};
Pending g_pending[kMaxHeroes];

void ApplyPending() {
    if (CurrentRole() != Role::Guest || BattleIsLive()) return;
    uintptr_t party[kMaxHeroes] = {};
    const int np = Party(party);
    auto toggle = reinterpret_cast<ToggleFn>(g_base + kHero_ToggleSkill);
    for (auto& p : g_pending) {
        if (!p.guid) continue;
        uintptr_t hero = 0;
        for (int i = 0; i < np; ++i) if (ActorGuid(party[i]) == p.guid) hero = party[i];
        char who[48] = {};
        if (!hero) {
            Logf("skills: the host changed the skills of a hero (id %u) not in this party -- skipped",
                 p.guid);
            p = Pending{};
            continue;
        }
        ActorName(hero, who, sizeof(who));
        unsigned have[kMaxSlots] = {};
        int k = Selected(hero, have);
        bool ok = k >= 0;
        __try {
            for (int i = 0; ok && i < k; ++i) {          // off first: the 4-skill limit
                bool wanted = false;
                for (int j = 0; j < p.n; ++j) wanted |= p.slots[j] == have[i];
                if (!wanted) toggle(hero, have[i]);
            }
            k = Selected(hero, have);
            for (int j = 0; ok && j < p.n; ++j) {
                bool there = false;
                for (int i = 0; i < k; ++i) there |= have[i] == p.slots[j];
                if (!there) toggle(hero, p.slots[j]);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ok = false;
        }
        k = Selected(hero, have);
        bool same = ok && k == p.n;
        for (int j = 0; same && j < p.n; ++j) {
            bool there = false;
            for (int i = 0; i < k; ++i) there |= have[i] == p.slots[j];
            same = there;
        }
        char list[80] = {};
        Describe(p.slots, p.n, list, sizeof(list));
        if (same) Logf("skills: %s now has the host's skills here too (slots %s)", who, list);
        else Logf("skills: %s could NOT be given the host's skills (slots %s) -- this game "
                  "refused the change", who, list);
        p = Pending{};
    }
}

void TestSwap() {
    static int mode = -1;
    static bool done = false;
    static int frames = 0;
    if (mode < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        mode = static_cast<int>(DdcIniInt("diag", "test_skill_swap", 0, ini));
        if (mode) Logf("skills: TEST -- this game will swap one of the lead hero's skills");
    }
    if (mode != 1 || done || CurrentRole() != Role::Host || !NetPeerConnected()) return;
    if (BattleIsLive()) { frames = 0; return; }
    if (++frames < 300) return;
    done = true;
    uintptr_t party[kMaxHeroes] = {};
    if (Party(party) < 1) return;
    const uintptr_t hero = party[0];
    unsigned sel[kMaxSlots] = {};
    const int k = Selected(hero, sel);
    const unsigned slots = SlotCount(hero);
    if (k < 1 || slots == 0) {
        Logf("skills: TEST -- the lead hero's skills could not be read; no swap");
        return;
    }
    auto toggle = reinterpret_cast<ToggleFn>(g_base + kHero_ToggleSkill);
    for (unsigned u = 0; u < slots; ++u) {
        bool equipped = false;
        for (int i = 0; i < k; ++i) equipped |= sel[i] == u;
        if (equipped) continue;
        unsigned long long off_r = 0, on_r = 0;
        __try {
            off_r = toggle(hero, sel[0]);
            on_r = (off_r & 0xFF) ? toggle(hero, u) : 0;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            Logf("skills: TEST -- the game's skill toggle raised an exception");
            return;
        }
        if ((off_r & 0xFF) && !(on_r & 0xFF)) {   // that slot is locked: put the old one back
            __try { toggle(hero, sel[0]); } __except (EXCEPTION_EXECUTE_HANDLER) {}
            continue;
        }
        Logf("skills: TEST -- swapped slot %u for slot %u on the host (%s)", sel[0], u,
             (off_r & 0xFF) && (on_r & 0xFF) ? "the game accepted it" : "the game refused it");
        return;
    }
    Logf("skills: TEST -- no skill the lead hero could swap in");
}

}  // namespace

void PollSkillSelect() {
    if (!g_base) g_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (CurrentGameState() != 8 || CurrentRole() == Role::None) {
        for (auto& s : g_seen) s = Seen{};
        return;
    }
    ApplyPending();
    Watch();
    TestSwap();
}

void OnPeerSkillSelect(const SkillSelectMsg& m) {
    Pending* slot = nullptr;
    for (auto& p : g_pending) if (p.guid == m.guid) slot = &p;
    for (auto& p : g_pending) if (!slot && !p.guid) slot = &p;
    if (!slot) slot = &g_pending[0];
    slot->guid = m.guid;
    slot->n = m.count;
    for (int i = 0; i < m.count; ++i) slot->slots[i] = m.slots[i];
}

}  // namespace ddc
