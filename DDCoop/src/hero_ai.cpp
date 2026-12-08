// hero_ai.cpp -- heroes that fight sensibly while nobody is at the keyboard.
//
// See hero_ai.h for why this exists. The short version: the engine's autobattle
// rolls dice, and dice lose heroes.
//
// THE ENGINE'S OWN QUESTIONS, ASKED AT THE ENGINE'S OWN POINT.
// FUN_14059dfc0 (rva 0x5AAE30, the autobattle selector) is, decompiled:
//
//     n = actor->vtbl[0x58](actor, 1);                 // combat skill count
//     for i < n:
//         skill = actor->vtbl[0x60](actor, 1, i, 0);   // combat skill i
//         if (skill[0x3AC] == 0 && FUN_1405a1510(battle, actor, skill))
//             candidates += skill;                     // usable, has targets
//     return weighted_random(candidates);
//
// and FUN_1405a1510 starts by building the skill's valid-target list with
// FUN_14059da60(battle, &vec, actor, skill, 0) -- a std::vector<Actor*> it frees
// with FUN_140231fd0. Every call below is one of those, made from inside that
// same selector with the same arguments, so nothing is asked that the engine
// was not about to ask itself. The addresses are checked against the call
// instructions in this build's code before any of them is used.

#include "hero_ai.h"

#include <windows.h>
#include <cstdio>
#include <cstring>

#include "battle_probe.h"
#include "controller.h"
#include "dd_offsets.h"
#include "ini_gate.h"
#include "log.h"
#include "monster_view.h"
#include "net.h"
#include "player_monster.h"
#include "retreat_probe.h"
#include "sync_barrier.h"

namespace ddc {
namespace {

constexpr ptrdiff_t kRva_AutoSelect   = 0x5AAE30;
constexpr ptrdiff_t kRva_SkillUsable  = 0x5AE3F0;
constexpr ptrdiff_t kRva_ValidTargets = 0x5AA8C0;
constexpr ptrdiff_t kRva_FreeVector   = 0x233DE0;
constexpr size_t    kAutoSelectSize   = 706;
constexpr size_t    kSkillUsableSize  = 237;

constexpr int kVtbl_CombatSkillCount = 0x58 / 8;
constexpr int kVtbl_CombatSkill      = 0x60 / 8;

// Skill fields read by the selector and the target builder.
constexpr ptrdiff_t kSkill_IsMove      = 0x3AC;   // non-zero: the engine skips it
constexpr ptrdiff_t kSkill_TargetsSide = 0x90;    // hero skill: 1 = aims at allies
constexpr ptrdiff_t kSkill_NameOff     = 0x08;
constexpr ptrdiff_t kSkill_CategoryOff = 0x50;
constexpr ptrdiff_t kHero_Stress       = 0x12FC;

using CountFn   = int (*)(uintptr_t actor, char kind);
using GetFn     = uintptr_t (*)(uintptr_t actor, char kind, unsigned index, uint64_t level);
using UsableFn  = char (*)(uintptr_t battle, uintptr_t actor, uintptr_t skill);
using TargetsFn = uintptr_t* (*)(uintptr_t battle, uintptr_t* out, uintptr_t actor,
                                 uintptr_t skill, uint64_t zero);
using FreeFn    = void (*)(uintptr_t* vec);

bool g_enabled = false;        // verified against this game build
bool g_active = false;         // switched on (F8 / the panel / [diag] hero_ai)
bool g_may_retreat = true;     // hero_ai=2 fights every battle to the end
UsableFn  g_usable = nullptr;
TargetsFn g_targets = nullptr;
FreeFn    g_free = nullptr;

// The plan for the turn in progress: which actor, which skill, aimed at what.
struct Plan {
    uintptr_t actor;
    uintptr_t skill;
    uintptr_t target;
    unsigned long clock;
};
Plan g_plan = {};

// A move the AI chose: which hero, the rank it is heading for, and the turn.
struct MovePlan {
    uintptr_t actor;
    int want_rank;          // 0 = rank 1 (front)
    unsigned long clock;
};
MovePlan g_move = {};

// Which way a positive move amount goes, learned from the first move the engine
// performs (a knockback counts): +1 = towards the back, -1 = towards the front,
// 0 = not seen yet. Measured rather than assumed, because a move pointed the
// wrong way is the one mistake this feature could make.
int g_move_sign = 0;

int RankOf(unsigned mask) {
    for (int i = 0; i < 8; ++i) if (mask & (1u << i)) return i;
    return -1;
}

// Highest HP seen per guid. The hero's maximum HP has no confirmed field yet, so
// "hurt" is judged against the most this hero has had in this process. Wrong in
// one direction only: a hero who starts the session wounded reads as healthier
// than they are, which makes the AI heal late rather than heal pointlessly.
struct HpSeen { unsigned guid; float max; };
HpSeen g_hp_seen[32] = {};

template <typename T>
bool SafeRead(uintptr_t addr, T* out) {
    if (!addr || IsBadReadPtr(reinterpret_cast<void*>(addr), sizeof(T))) return false;
    __try {
        *out = *reinterpret_cast<volatile T*>(addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void CopyStr(uintptr_t at, char* out, size_t cap) {
    out[0] = 0;
    if (!at || IsBadReadPtr(reinterpret_cast<void*>(at), cap)) return;
    __try {
        memcpy(out, reinterpret_cast<const void*>(at), cap - 1);
        out[cap - 1] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
    }
}

bool CallsTarget(uintptr_t fn, size_t size, uintptr_t want) {
    if (IsBadReadPtr(reinterpret_cast<void*>(fn), size)) return false;
    const unsigned char* p = reinterpret_cast<const unsigned char*>(fn);
    for (size_t i = 0; i + 5 <= size; ++i) {
        if (p[i] != 0xE8) continue;
        int32_t rel = 0;
        memcpy(&rel, p + i + 1, 4);
        if (fn + i + 5 + static_cast<intptr_t>(rel) == want) return true;
    }
    return false;
}

float NoteHp(unsigned guid, float hp) {
    for (auto& s : g_hp_seen) {
        if (s.guid == guid) {
            if (hp > s.max) s.max = hp;
            return s.max;
        }
    }
    for (auto& s : g_hp_seen) {
        if (!s.guid) { s.guid = guid; s.max = hp; return hp; }
    }
    return hp;
}

float HpRatio(unsigned guid, float hp) {
    const float mx = NoteHp(guid, hp);
    return mx > 0.0f ? hp / mx : 1.0f;
}

// A HERO'S REAL MAXIMUM, Actor+0x80 (float): the STATS dumps of 2026-10-23 read
// 33 / 23 / 22 / 24 for Reynauld / Dismas / Painel / Espec, the "x / max" the
// game shows. The highest HP seen (above) underrated a hero first seen hurt.
constexpr ptrdiff_t kHero_MaxHp = 0x80;

float HeroHpRatio(uintptr_t actor, unsigned guid, float hp) {
    float mx = 0.0f;
    SafeRead(actor + kHero_MaxHp, &mx);
    const float seen = NoteHp(guid, hp);
    if (!(mx >= 1.0f && mx <= 1000.0f)) mx = seen;
    return mx > 0.0f ? (hp > 0.0f ? hp : 0.0f) / mx : 1.0f;
}

// --- engine calls, each fenced ----------------------------------------------

int CombatSkillCount(uintptr_t actor) {
    uintptr_t vtbl = 0, fn = 0;
    if (!SafeRead(actor, &vtbl) || !SafeRead(vtbl + kVtbl_CombatSkillCount * 8, &fn) || !fn) {
        return 0;
    }
    __try {
        return reinterpret_cast<CountFn>(fn)(actor, 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

uintptr_t CombatSkill(uintptr_t actor, unsigned index) {
    uintptr_t vtbl = 0, fn = 0;
    if (!SafeRead(actor, &vtbl) || !SafeRead(vtbl + kVtbl_CombatSkill * 8, &fn) || !fn) return 0;
    __try {
        return reinterpret_cast<GetFn>(fn)(actor, 1, index, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

bool SkillUsable(uintptr_t battle, uintptr_t actor, uintptr_t skill) {
    __try {
        return g_usable(battle, actor, skill) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Copies the skill's valid targets out of the engine's vector, then lets the
// engine free the vector it allocated.
int ValidTargets(uintptr_t battle, uintptr_t actor, uintptr_t skill, uintptr_t* out, int cap) {
    uintptr_t vec[3] = {};
    int n = 0;
    __try {
        g_targets(battle, vec, actor, skill, 0);
        const uintptr_t begin = vec[0], end = vec[1];
        if (begin && end > begin) {
            const size_t total = (end - begin) / 8;
            for (size_t i = 0; i < total && n < cap; ++i) {
                const uintptr_t a = *reinterpret_cast<uintptr_t*>(begin + i * 8);
                if (a) out[n++] = a;
            }
        }
        if (vec[0]) g_free(vec);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return n;
}

// --- judging ----------------------------------------------------------------

// Creatures worth killing first: they summon, heal, buff their side, or deal
// stress, which is what turns a won fight into a lost expedition.
int ClassPriority(const char* id) {
    static const char* const kFirst[] = {
        "swine_drummer", "necromancer", "cultist_acolyte", "bone_courtier",
        "madman", "pelagic_shaman", "fungal_artillery", "ectoplasm",
        "gargoyle", "cultist_priest", "bone_bearer", "brigand_fusilier",
        "bone_arbalist", "brigand_raider", "drowned_crew", "sea_maggot",
        "webber", "rattler", "chevalier", "maggot", "ghoul", "unclean_giant",
        "carrion_eater", "swine_wretch",
    };
    static const int kScore[] = {
        90, 90, 80, 80,
        80, 80, 70, 40,
        40, 60, 60, 50,
        50, 40, 30, 20,
        40, 40, 20, 10, 20, 20,
        10, 5,
    };
    if (!id || !id[0]) return 0;
    for (size_t i = 0; i < sizeof(kFirst) / sizeof(kFirst[0]); ++i) {
        if (strstr(id, kFirst[i])) return kScore[i];
    }
    return 0;
}

bool IsHealName(const char* n) {
    static const char* const kHeal[] = {
        "heal", "grace", "comfort", "medic", "bandage", "dressing", "reconstruct",
        "redeem", "lick", "regen", "salve", "suture", "mend", "rejuvenat",
    };
    for (const char* k : kHeal) if (strstr(n, k)) return true;
    return false;
}

bool IsStressHealName(const char* n) {
    static const char* const kStress[] = {
        "inspiring", "rally", "encourag", "hymn", "tune", "sermon", "bolster",
        "command", "cheer",
    };
    for (const char* k : kStress) if (strstr(n, k)) return true;
    return false;
}

struct Judged {
    int score;
    uintptr_t target;
    char why[96];
};

// How much we want to hit this actor. Heroes are never enemy targets here: a
// hero skill aimed at the enemy side only ever lists monsters and corpses.
int EnemyScore(uintptr_t t, bool* living, char* label, size_t cap, bool* killable = nullptr) {
    const ControllerTable& table = BattleControllers();
    const ActorSlot* slot = table.count() > 0 ? table.ByActor(t) : nullptr;
    ViewMonster m{};
    ReadMonsterView(t, slot ? slot->guid : 0, slot ? slot->rank_mask : 0,
                    slot ? slot->name : "", &m);
    const bool corpse = (slot == nullptr) || strstr(m.id_name, "corpse") != nullptr;
    *living = !corpse;

    int s = 100;
    if (corpse) {
        s -= 150;
    } else {
        s += ClassPriority(m.id_name);
        if (m.hp_max > 0.0f) {
            s += static_cast<int>((1.0f - m.hp / m.hp_max) * 40.0f);
        }
        if (m.hp > 0.0f && m.hp <= 5.0f) {
            s += 45;                                    // likely to die to one hit
            if (killable) *killable = true;
        }
    }
    snprintf(label, cap, "%s (%.0f/%.0f hp%s)", m.name[0] ? m.name : "?", m.hp, m.hp_max,
             corpse ? ", corpse" : "");
    return s;
}

// --- retreat state ------------------------------------------------------------

uintptr_t g_retreat_actor = 0;       // the hero whose turn is being held
bool g_hold_barrier = false;          // held because the other player is loading
bool g_retreat_tried = false;         // one attempt per battle
int g_retreat_polls = 0;

// Skill number fields, logged once per skill so the damage modifier can be
// identified from real skills (a mark or a pull has none).
int32_t g_probed_ids[64] = {};
int g_probed = 0;

void ProbeSkillOnce(uintptr_t skill, const char* name) {
    int32_t id = 0;
    if (!SafeRead(skill + off::kSkill_Id, &id)) return;
    for (int i = 0; i < g_probed; ++i) if (g_probed_ids[i] == id) return;
    if (g_probed < 64) g_probed_ids[g_probed++] = id;
    char line[256] = {};
    int w = 0;
    for (ptrdiff_t o = 0x370; o < 0x3A4; o += 4) {
        float f = 0.0f;
        SafeRead(skill + o, &f);
        w += snprintf(line + w, sizeof(line) - static_cast<size_t>(w), " +%X=%.3g",
                      static_cast<unsigned>(o), f);
        if (w >= static_cast<int>(sizeof(line))) break;
    }
    Logf("[diag] hero AI skill %s:%s", name, line);
}

// A hero skill that aims at the enemy but is there to set something up rather
// than to hurt. Until the damage modifier is confirmed, known by name.
bool IsUtilityName(const char* n) {
    static const char* const kUtility[] = {"tag", "mark", "hither", "taunt", "pull"};
    for (const char* k : kUtility) if (strstr(n, k)) return true;
    return false;
}

} // namespace

bool HeroAiWantsRetreat(uintptr_t actor) {
    if (!HeroAiEnabled() || !actor) return false;
    if (g_retreat_actor == actor) return true;     // asked again for the same turn

    // The other player is still loading this fight: a person could not click
    // either (the barrier holds input), so the AI does not act either. The turn
    // waits in skill selection and is answered once the barrier lets go.
    if (BarrierHolding()) {
        g_retreat_actor = actor;
        g_retreat_polls = 0;
        g_hold_barrier = true;
        Logf("HERO AI: waiting -- the other player is still loading this fight");
        return true;
    }
    if (g_retreat_tried || !g_may_retreat) return false;

    const ControllerTable& table = BattleControllers();
    if (table.count() <= 0) return false;
    int heroes = 0, at_door = 0, low = 0;
    float enemy_hp = 0.0f, enemy_max = 0.0f;
    for (int i = 0; i < table.count(); ++i) {
        const ActorSlot& c = table.slots()[i];
        if (c.is_hero) {
            float hp = 0.0f;
            SafeRead(c.actor + off::kActor_CurrentHp, &hp);
            ++heroes;
            if (hp < 0.5f) ++at_door;                  // on death's door
            else if (HeroHpRatio(c.actor, c.guid, hp) <= 0.3f) ++low;
        } else {
            ViewMonster m{};
            ReadMonsterView(c.actor, c.guid, c.rank_mask, c.name, &m);
            if (m.hp_max > 0.0f) {
                enemy_hp += m.hp;
                enemy_max += m.hp_max;
            }
        }
    }
    if (heroes == 0 || enemy_max <= 0.0f) return false;
    const float enemy_left = enemy_hp / enemy_max;

    // A fight is lost when heroes are about to die and the enemy is not.
    const bool lost = (at_door >= 1 && enemy_left > 0.35f) ||
                      (low >= 2 && enemy_left > 0.5f) ||
                      (heroes <= 1 && enemy_left > 0.25f);
    if (!lost) return false;

    g_retreat_actor = actor;
    g_retreat_polls = 0;
    Logf("HERO AI: RETREATING -- %d hero(es) on death's door, %d badly hurt, enemy still "
         "at %.0f%% health", at_door, low, enemy_left * 100.0f);
    return true;
}

bool HeroAiRetreatPending(uintptr_t actor) {
    return HeroAiEnabled() && actor && g_retreat_actor == actor;
}

namespace {
// Answer a turn the engine is waiting on, the way a click does: through the
// parked-skill field.
bool ParkChoice(uintptr_t battle, uintptr_t actor) {
    const uintptr_t skill = HeroAiChoose(battle, actor, false);
    if (!skill) return false;
    const uintptr_t slot = actor + off::kActor_ParkedSkill;
    if (IsBadWritePtr(reinterpret_cast<void*>(slot), sizeof(uintptr_t))) return false;
    __try {
        *reinterpret_cast<volatile uintptr_t*>(slot) = skill;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    NoteTurnAnswered(actor, DecisionClock());
    return true;
}
} // namespace

void HeroAiPollTurn(uintptr_t battle, uintptr_t actor) {
    if (!HeroAiRetreatPending(actor)) {
        // SWITCHED ON WHILE A HERO WAS ALREADY WAITING FOR A CLICK. The engine
        // chose "wait for the player" before the switch, so the AI's selector
        // will not be asked this turn. A hero of ours still choosing well after
        // the turn opened is that case: answer it through the parked skill.
        static uintptr_t w_actor = 0;
        static unsigned long w_clock = 0;
        static int w_polls = 0;
        if (!HeroAiEnabled()) { w_actor = 0; return; }
        const ControllerTable& t = BattleControllers();
        const ActorSlot* me = t.count() > 0 ? t.ByActor(actor) : nullptr;
        if (!me || !me->is_hero || me->controller != Controller::Local) return;
        if (actor != w_actor || DecisionClock() != w_clock) {
            w_actor = actor;
            w_clock = DecisionClock();
            w_polls = 0;
            return;
        }
        // Not while another player loads this fight (2026-10-24): this path played
        // Dismas's turn 200 ms after the host sent its save, the loading guest
        // arrived on that turn while the host was on the next, and the turn order
        // parted (STALL, a second reload). A person could not click now either.
        if (BarrierHolding()) {
            w_polls = 0;
            return;
        }
        if (++w_polls != 45) return;
        if (ParkChoice(battle, actor)) {
            Logf("HERO AI: took over a turn that was waiting for a click");
        }
        return;
    }
    if (g_hold_barrier) {
        if (BarrierHolding()) return;
        g_hold_barrier = false;                     // loaded: play the turn
    } else {
        ++g_retreat_polls;
        if (g_retreat_polls == 2) {                 // the turn is really waiting now
            g_retreat_tried = true;
            RetreatPartyNow(battle);
            return;
        }
        if (g_retreat_polls < 90) return;           // give the retreat time to take
    }

    // Still choosing a skill a second and a half after retreating: this fight
    // cannot be left. Fight on with the best skill, answered the way a player's
    // click is -- through the parked-skill field the engine is waiting on.
    g_retreat_actor = 0;
    if (!ParkChoice(battle, actor)) {
        Logf("HERO AI: could not retreat and found no skill -- this turn needs a click");
        return;
    }
    Logf("HERO AI: answering the held turn -- fighting on");
}

bool HeroAiPendingMove(uintptr_t actor, int* want) {
    if (!HeroAiEnabled() || !actor || g_move.actor != actor ||
        g_move.clock != DecisionClock()) {
        return false;
    }
    if (want) *want = g_move.want_rank;
    return true;
}

int HeroAiAdjustMove(uintptr_t actor, int amount) {
    if (!HeroAiEnabled() || !g_move.actor || g_move.actor != actor ||
        g_move.clock != DecisionClock()) {
        return amount;
    }
    const int want_rank = g_move.want_rank;
    g_move = MovePlan{};
    unsigned rm = 0;
    SafeRead(actor + off::kActor_RankMask, &rm);
    // The engine's argument is the DESTINATION rank index, not a shift: its own
    // code treats "move to the rank you stand in" as a pass (Actor_MoveSkill
    // decompiled: param_3 == current rank -> "/general/char/pass").
    if (want_rank == RankOf(rm) || RankOf(rm) < 0) return amount;
    if (want_rank != amount) {
        Logf("HERO AI: move pointed at rank %d (the game had rank %d)", want_rank + 1,
             amount + 1);
    }
    return want_rank;
}

void HeroAiLearnMove(int amount, unsigned mask_before, unsigned mask_after) {
    const int before = RankOf(mask_before), after = RankOf(mask_after);
    if (!amount || before < 0 || after < 0 || before == after) return;
    const int sign = ((after > before) == (amount > 0)) ? 1 : -1;
    if (sign == g_move_sign) return;
    g_move_sign = sign;
    Logf("hero AI: a move of %d took an actor from rank %d to rank %d -- a positive "
         "amount moves %s", amount, before + 1, after + 1,
         sign > 0 ? "towards the back" : "towards the front");
}

void HeroAiBattleOver() {
    g_move = MovePlan{};
    g_retreat_actor = 0;
    g_hold_barrier = false;
    g_retreat_tried = false;
    g_retreat_polls = 0;
    g_plan = Plan{};
}

void InstallHeroAi(uintptr_t module_base, uintptr_t autoselect_fn, int enabled) {
    if (!module_base || autoselect_fn - module_base != static_cast<uintptr_t>(kRva_AutoSelect)) {
        Logf("hero AI: NOT STARTED -- the autobattle selector is at rva 0x%llX, not 0x%llX; "
             "this is a different game build and the engine calls it relies on are unverified",
             static_cast<unsigned long long>(autoselect_fn ? autoselect_fn - module_base : 0),
             static_cast<unsigned long long>(kRva_AutoSelect));
        return;
    }
    const uintptr_t usable = module_base + kRva_SkillUsable;
    const uintptr_t targets = module_base + kRva_ValidTargets;
    const uintptr_t freevec = module_base + kRva_FreeVector;
    const bool ok = CallsTarget(autoselect_fn, kAutoSelectSize, usable) &&
                    CallsTarget(autoselect_fn, kAutoSelectSize, freevec) &&
                    CallsTarget(usable, kSkillUsableSize, targets) &&
                    CallsTarget(usable, kSkillUsableSize, freevec);
    if (!ok) {
        Logf("hero AI: NOT STARTED -- the selector's code does not call the helpers it "
             "should; the engine calls it relies on are unverified in this build");
        return;
    }
    g_usable = reinterpret_cast<UsableFn>(usable);
    g_targets = reinterpret_cast<TargetsFn>(targets);
    g_free = reinterpret_cast<FreeFn>(freevec);
    g_enabled = true;
    // The engine checks are verified on BOTH sides -- the guest needs them to
    // tell a monster with nothing usable from one waiting for a decision. The
    // AI only ever plays heroes this player has the seat for (controller Local).
    g_active = enabled != 0;
    g_may_retreat = (enabled != 2);
    Logf("hero AI ready -- %s (F8 or the co-op panel switches it)",
         g_active ? "ON from the start" : "off");
}

// DEVELOPER TEST ONLY: [diag] test_prefer_target=<part of a name> -- the hero AI
// attacks a living enemy whose name contains it whenever it can (e.g. "Bone", to
// hit the Necromancer's summons -- the AI otherwise always aims at the boss).
bool PreferredTarget(uintptr_t actor) {
    static char want[32] = {};
    static bool read = false;
    if (!read) {
        read = true;
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        DdcIniStr("diag", "test_prefer_target", "", want, sizeof(want), ini);
        if (want[0]) Logf("[diag] hero AI prefers targets named like \"%s\"", want);
    }
    if (!want[0]) return false;
    char nm[48] = {};
    ActorName(actor, nm, sizeof(nm));
    return strstr(nm, want) != nullptr;
}

bool HeroAiEnabled() { return g_enabled && g_active; }
bool HeroAiAvailable() { return g_enabled; }

uintptr_t FindCombatSkillById(uintptr_t actor, int32_t skill_id) {
    if (!g_enabled || !actor) return 0;
    const int count = CombatSkillCount(actor);
    for (int i = 0; i < count && i < 16; ++i) {
        const uintptr_t sk = CombatSkill(actor, static_cast<unsigned>(i));
        int32_t id = 0;
        if (sk && SafeRead(sk + off::kSkill_Id, &id) && id == skill_id) return sk;
    }
    return 0;
}

bool HeroHasNothingToDo(uintptr_t battle, uintptr_t actor) {
    if (!g_enabled || !battle || !actor) return false;
    const int count = CombatSkillCount(actor);
    if (count <= 0 || count > 12) return false;
    bool has_move = false;
    for (int i = 0; i < count; ++i) {
        const uintptr_t skill = CombatSkill(actor, static_cast<unsigned>(i));
        if (!skill) continue;
        unsigned char is_move = 0;
        SafeRead(skill + kSkill_IsMove, &is_move);
        if (is_move) { has_move = true; continue; }
        uintptr_t list[8] = {};
        if (SkillUsable(battle, actor, skill) && ValidTargets(battle, actor, skill, list, 8) > 0) {
            return false;
        }
    }
    if (!has_move) return true;
    // A move needs another living hero to change places with.
    const ControllerTable& t = BattleControllers();
    for (int i = 0; i < t.count(); ++i) {
        const ActorSlot& c = t.slots()[i];
        if (c.is_hero && c.actor != actor) return false;
    }
    return true;
}

bool EngineSkillUsable(uintptr_t battle, uintptr_t actor, uintptr_t skill) {
    if (!g_enabled || !battle || !actor || !skill) return false;
    return SkillUsable(battle, actor, skill);
}

void SetHeroAiActive(bool on) {
    if (!g_enabled || on == g_active) return;
    g_active = on;
    // Anything held for the AI is let go: a turn it was holding simply waits for
    // a click, exactly as it would have without the AI.
    g_retreat_actor = 0;
    g_hold_barrier = false;
    g_plan = Plan{};
    Logf("hero AI %s", on ? "ON -- the heroes play themselves (F8 to take over)"
                          : "OFF -- the heroes are yours again");
}

uintptr_t HeroAiChoose(uintptr_t battle, uintptr_t actor, bool allow_move) {
    if (!HeroAiEnabled() || !battle || !actor) return 0;
    const ControllerTable& table = BattleControllers();
    const ActorSlot* me = table.count() > 0 ? table.ByActor(actor) : nullptr;
    if (!me || !me->is_hero || me->controller != Controller::Local) return 0;

    // The party's condition, for the heal and stress-heal decisions.
    float worst_ratio = 1.0f, worst_stress = 0.0f;
    for (int i = 0; i < table.count(); ++i) {
        const ActorSlot& c = table.slots()[i];
        if (!c.is_hero) continue;
        float hp = 0.0f, st = 0.0f;
        SafeRead(c.actor + off::kActor_CurrentHp, &hp);
        SafeRead(c.actor + kHero_Stress, &st);
        // Death's Door (0 hp) counts: it is the worst there is, and it was left out.
        const float r = HeroHpRatio(c.actor, c.guid, hp);
        if (r < worst_ratio) worst_ratio = r;
        if (st > worst_stress) worst_stress = st;
    }

    const int count = CombatSkillCount(actor);
    if (count <= 0 || count > 12) return 0;

    // WHERE THIS HERO WANTS TO STAND: every rank any of its skills can be used
    // from. A Musketeer shoved to the front has none of its shots, and standing
    // there doing nothing is how a party loses a fight it should win.
    //
    // Not "any skill works here": a Musketeer at rank 1 can still fire Skeet Shot,
    // but three of its four shots need the back. So each rank is scored by how
    // many skills can be used from it, and the preferred ranks are the best ones.
    uintptr_t move_skill = 0;
    int per_rank[4] = {};
    for (int i = 0; i < count; ++i) {
        const uintptr_t skill = CombatSkill(actor, static_cast<unsigned>(i));
        if (!skill) continue;
        unsigned char is_move = 0;
        SafeRead(skill + kSkill_IsMove, &is_move);
        if (is_move) {
            move_skill = skill;
            continue;
        }
        unsigned lm = 0;
        if (!SafeRead(skill + off::kSkill_LaunchRankMask, &lm)) continue;
        for (int r = 0; r < 4; ++r) if (lm & (1u << r)) ++per_rank[r];
    }
    int most = 0;
    for (int r = 0; r < 4; ++r) if (per_rank[r] > most) most = per_rank[r];
    unsigned prefer = 0;
    for (int r = 0; r < 4; ++r) if (most > 0 && per_rank[r] == most) prefer |= 1u << r;
    unsigned my_mask = 0;
    SafeRead(actor + off::kActor_RankMask, &my_mask);
    const int my_rank = RankOf(my_mask);
    const int here = (my_rank >= 0 && my_rank < 4) ? per_rank[my_rank] : 0;

    uintptr_t best_skill = 0, best_target = 0;
    int best_score = -100000;
    bool best_urgent = false;      // a heal for a dying ally, or a likely kill
    char best_why[160] = {};
    char options[512] = {};
    int ow = 0;
    bool any_living_enemy = false;

    // Two passes: the first only learns whether any attack can reach a living
    // enemy, which decides whether a corpse is worth a swing at all.
    for (int pass = 0; pass < 2; ++pass) {
        for (int i = 0; i < count; ++i) {
            const uintptr_t skill = CombatSkill(actor, static_cast<unsigned>(i));
            if (!skill) continue;
            unsigned char is_move = 0, allies = 0;
            SafeRead(skill + kSkill_IsMove, &is_move);
            SafeRead(skill + kSkill_TargetsSide, &allies);
            if (is_move) continue;                          // the engine skips these too
            if (!SkillUsable(battle, actor, skill)) continue;

            uintptr_t list[8] = {};
            const int n = ValidTargets(battle, actor, skill, list, 8);
            if (n <= 0) continue;

            char name[32] = {};
            CopyStr(skill + kSkill_NameOff, name, sizeof(name));
            if (pass == 1) ProbeSkillOnce(skill, name);

            int score = -100000;
            uintptr_t target = 0;
            char why[160] = {};
            bool urgent = false;

            if (allies) {
                if (pass == 0) continue;
                // An ally skill: worth it for healing or stress, otherwise it is a
                // buff or a guard, which beats doing nothing and loses to a hit.
                uintptr_t low = 0;
                float low_ratio = 2.0f;
                bool self_in_reach = false;
                for (int k = 0; k < n; ++k) {
                    const ActorSlot* a = table.ByActor(list[k]);
                    float hp = 0.0f;
                    SafeRead(list[k] + off::kActor_CurrentHp, &hp);
                    const float r = (a && a->is_hero) ? HeroHpRatio(list[k], a->guid, hp)
                                                      : (a ? HpRatio(a->guid, hp) : 1.0f);
                    if (list[k] == actor) self_in_reach = true;
                    // The one in most danger; on a tie, an ally before the healer.
                    if (r < low_ratio || (r == low_ratio && low == actor)) {
                        low_ratio = r;
                        low = list[k];
                    }
                }
                target = low;
                (void)self_in_reach;
                // THE ONE IN MOST DANGER FIRST -- the healer only when that is the
                // healer. "Its own life first" (a Flagellant bled out healing allies
                // who were fine) became a Vestal at 12% healing herself while an ally
                // lay on Death's Door (user, 2026-10-23). A heal for anyone under 40%
                // outranks everything but a kill, as the healer's own did.
                if (IsHealName(name) && low_ratio < 0.4f) {
                    urgent = true;
                    score = 200 + static_cast<int>((1.0f - low_ratio) * 100.0f);
                    if (low == actor) {
                        snprintf(why, sizeof(why), "heal itself, at %.0f%%", low_ratio * 100.0f);
                    } else {
                        const ActorSlot* la = table.ByActor(low);
                        snprintf(why, sizeof(why), "heal %s, at %.0f%%",
                                 la && la->name[0] ? la->name : "an ally", low_ratio * 100.0f);
                    }
                } else if (IsHealName(name) && low_ratio < 0.5f) {
                    urgent = low_ratio < 0.35f;
                    score = 150 + static_cast<int>((1.0f - low_ratio) * 100.0f);
                    snprintf(why, sizeof(why), "heal, lowest ally at %.0f%%", low_ratio * 100.0f);
                } else if (IsHealName(name)) {
                    // Nobody needs it: a heal on a healthy party is a wasted turn.
                    score = 5;
                    snprintf(why, sizeof(why), "heal, but nobody is hurt (lowest %.0f%%)",
                             low_ratio * 100.0f);
                } else if (IsStressHealName(name)) {
                    // STRESS RELIEF IS NOT A TURN'S WORK WHILE THE FIGHT IS ON. A Crusader
                    // spent every turn on Inspiring Cry (a few points of stress, one
                    // ally) at party stress 62-74 while the Pelagic Guardian stood at
                    // full health (2026-09-13, user report), and aimed it at himself.
                    // Aim at the most stressed ally it reaches; beat an attack only
                    // when that ally is close to breaking, or once nothing living is left.
                    uintptr_t tense = 0;
                    float tense_stress = -1.0f;
                    for (int k = 0; k < n; ++k) {
                        float st = 0.0f;
                        SafeRead(list[k] + kHero_Stress, &st);
                        if (st > tense_stress) { tense_stress = st; tense = list[k]; }
                    }
                    target = tense;
                    if (tense_stress >= 85.0f) {
                        score = 160 + static_cast<int>(tense_stress - 85.0f);
                        snprintf(why, sizeof(why), "stress relief, an ally at %.0f stress is close "
                                 "to breaking", tense_stress);
                    } else if (!any_living_enemy && tense_stress >= 30.0f) {
                        score = 60;
                        snprintf(why, sizeof(why), "stress relief, no living enemy in reach "
                                 "(ally at %.0f)", tense_stress);
                    } else {
                        score = 25;
                        snprintf(why, sizeof(why), "stress relief can wait (most stressed ally "
                                 "in reach at %.0f)", tense_stress);
                    }
                } else if (!any_living_enemy) {
                    score = 20;                      // nothing alive to hit anyway
                    snprintf(why, sizeof(why), "support, no living enemy in reach");
                } else {
                    score = 40;
                    snprintf(why, sizeof(why), "support");
                }
            } else {
                int s_best = -100000;
                uintptr_t t_best = 0;
                bool t_kill = false;
                char t_label[80] = {};
                for (int k = 0; k < n; ++k) {
                    bool living = false, killable = false;
                    char label[80] = {};
                    int s = EnemyScore(list[k], &living, label, sizeof(label), &killable);
                    if (living && PreferredTarget(list[k])) s += 1000;
                    if (living) any_living_enemy = true;
                    if (s > s_best) {
                        s_best = s;
                        t_best = list[k];
                        t_kill = killable;
                        strncpy_s(t_label, label, _TRUNCATE);
                    }
                }
                urgent = t_kill && !IsUtilityName(name);
                if (pass == 0) continue;
                // A corpse is only worth hitting when nothing living is in reach:
                // leaving only corpses standing is what calls the reinforcements.
                if (s_best < 0 && !any_living_enemy) s_best = 30;
                score = s_best - i * 2;                  // earlier skills: usually the main hit
                // A mark or a pull does no damage of its own. Worth a turn only
                // when nothing else reaches; never worth repeating forever.
                if (IsUtilityName(name)) score = s_best > 0 ? 45 : 15;
                target = t_best;
                snprintf(why, sizeof(why), "attack %s", t_label);
            }

            ow += snprintf(options + ow, sizeof(options) - static_cast<size_t>(ow),
                           "%s%s=%d", ow ? ", " : "", name[0] ? name : "?", score);
            if (ow >= static_cast<int>(sizeof(options))) ow = sizeof(options) - 1;
            if (score > best_score) {
                best_score = score;
                best_urgent = urgent;
                best_skill = skill;
                best_target = target;
                snprintf(best_why, sizeof(best_why), "%s: %s", name[0] ? name : "?", why);
            }
        }
    }

    // REPOSITION when out of place or out of options -- unless something urgent
    // is available right here (a heal for a dying ally, a likely kill).
    {
        // Out of place: at most half as many skills work here as at its best rank.
        const bool out_of_place = prefer && my_rank >= 0 && !(prefer & (1u << my_rank)) &&
                                  here * 2 <= most;
        const bool idle = !best_skill || best_score < 30;
        // Urgent is what cannot wait a turn: a heal for an ally about to fall, or
        // a blow likely to kill. A good-but-ordinary attack is not -- the score of
        // a Musketeer's one remaining shot at a Drummer was high enough to pin it
        // at rank 1 for a whole fight when the threshold was a number.
        const bool urgent = best_skill && best_urgent;
        if (allow_move && move_skill && (idle || (out_of_place && !urgent)) && prefer) {
            uintptr_t allies[8] = {};
            const int n = ValidTargets(battle, actor, move_skill, allies, 8);
            // Distance from a rank to the nearest preferred one.
            auto to_best = [&](int r) {
                int best = 99;
                for (int b = 0; b < 4; ++b) {
                    if (!(prefer & (1u << b))) continue;
                    const int d = r > b ? r - b : b - r;
                    if (d < best) best = d;
                }
                return best;
            };
            // A STEP TOWARDS the best ranks is worth taking even when one move
            // cannot reach them: a hero moves one or two places, so a Musketeer at
            // rank 1 whose shots need ranks 3-4 was offered only rank 2 and, being
            // told "rank 2 is not preferred", never moved at all.
            int want = -1, score_best = -99;
            uintptr_t want_actor = 0;
            const int here_dist = my_rank >= 0 ? to_best(my_rank) : 99;
            for (int k = 0; k < n; ++k) {
                unsigned rm = 0;
                if (!SafeRead(allies[k] + off::kActor_RankMask, &rm)) continue;
                const int r = RankOf(rm);
                if (r < 0 || r > 3 || r == my_rank) continue;
                const int gain = here_dist - to_best(r);          // ranks closer
                const int more = per_rank[r] - here;              // skills gained
                if (gain <= 0 && more <= 0) continue;
                const int sc = more * 10 + gain;
                if (sc > score_best) { score_best = sc; want = r; want_actor = allies[k]; }
            }
            if (want >= 0) {
                // A hero's move runs as a FRIENDLY skill aimed at the ally whose
                // place it takes (measured: "Renold uses skill id=16545747 on
                // Mortemer", and Renold was then hit by a rank 3-4 attack). So the
                // destination is chosen by aiming at that ally, through the same
                // target rewrite as any other skill.
                g_plan = Plan{actor, move_skill, want_actor, DecisionClock()};
                g_move = MovePlan{actor, want, DecisionClock()};
                Logf("HERO AI: %s moves from rank %d towards rank %d -- %s",
                     me->name[0] ? me->name : "hero", my_rank + 1, want + 1,
                     out_of_place ? "most of its skills do not work from where it stands"
                                  : "it has nothing useful to do here");
                return move_skill;
            }
            if (out_of_place) {
                Logf("HERO AI: %s is out of place at rank %d but cannot reach a rank its "
                     "skills work from", me->name[0] ? me->name : "hero", my_rank + 1);
            }
        } else if (!move_skill && prefer && my_rank >= 0 && !(prefer & (1u << my_rank)) &&
                   here * 2 <= most) {
            static uintptr_t said_for = 0;
            if (said_for != actor) {
                said_for = actor;
                Logf("HERO AI: %s is out of place at rank %d, but no move skill is among "
                     "its combat skills -- it fights from here", me->name[0] ? me->name : "hero",
                     my_rank + 1);
            }
        }
    }

    // Being low on health changes nothing if no heal exists; being out of
    // options is the engine's call, which is at least a legal one.
    if (!best_skill) {
        Logf("HERO AI: %s has no skill it understands here -- the game's own choice stands",
             me->name[0] ? me->name : "hero");
        return 0;
    }

    g_plan = Plan{actor, best_skill, best_target, DecisionClock()};
    float my_hp = 0.0f;
    SafeRead(actor + off::kActor_CurrentHp, &my_hp);
    Logf("HERO AI: %s (%.0f hp) -> %s  [options: %s]  party worst %.0f%% hp, %.0f stress",
         me->name[0] ? me->name : "hero", my_hp, best_why, options, worst_ratio * 100.0f,
         worst_stress);
    return best_skill;
}

void HeroAiApplyTarget(uintptr_t battle, uintptr_t actor, uintptr_t skill,
                       uintptr_t* targets) {
    if (!HeroAiEnabled() || !targets || !g_plan.actor) return;
    if (g_plan.actor != actor || g_plan.skill != skill || g_plan.clock != DecisionClock()) return;
    const uintptr_t want = g_plan.target;
    g_plan = Plan{};
    if (!want) return;

    uintptr_t begin = 0, end = 0;
    if (!SafeRead(reinterpret_cast<uintptr_t>(targets), &begin) ||
        !SafeRead(reinterpret_cast<uintptr_t>(targets) + 8, &end) || !begin) {
        return;
    }
    // Single-target skills only. A skill that hits several already hits what it
    // can, and rewriting one entry of a group could duplicate a target.
    if ((end - begin) / 8 != 1) return;
    uintptr_t current = 0;
    if (!SafeRead(begin, &current) || current == want) return;

    // Still a target the engine itself would accept, right now.
    uintptr_t list[8] = {};
    const int n = ValidTargets(battle, actor, skill, list, 8);
    bool valid = false;
    for (int k = 0; k < n; ++k) if (list[k] == want) valid = true;
    if (!valid) {
        Logf("HERO AI: the planned target is no longer valid -- keeping the game's");
        return;
    }
    __try {
        *reinterpret_cast<uintptr_t*>(begin) = want;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("HERO AI: could not aim the skill (write faulted) -- keeping the game's target");
        return;
    }
    char a[48] = {}, b[48] = {};
    ActorName(current, a, sizeof(a));
    ActorName(want, b, sizeof(b));
    Logf("HERO AI: aimed at %s instead of %s", b[0] ? b : "?", a[0] ? a : "?");
}

} // namespace ddc
