// camp_probe.cpp -- does camping happen on both machines, or only one?
//
// Camping has never been played in co-op. It is not a small corner either: the
// camp screen hands out buffs, heals, removes stress and consumes food, and all
// of that lands on the party the battle snapshots are compared against. If the
// guest never opens its camp, the two parties walk out of the campfire with
// different numbers and the first fight afterwards desyncs.
//
// This does not sync camping. It reports whether the camp screen opens on each
// side and when, which is the thing nobody can currently answer -- neither
// camping nor retreat appears in any log we have, because nothing is hooked.
//
// ADDRESSES FROM RTTI, in this binary: each function declares a lambda whose
// _Func_impl_no_alloc vtable names the enclosing function, and the code
// referencing that vtable is the function.
//
//     Overlay_Camp::Intro    0x707FF0   QEAAXAEAVRaidDisplay@@@Z -> void(RaidDisplay&)
//     Overlay_Camp::Skills   0x70A1E0   same shape
//
// Both take (this, RaidDisplay&): two register arguments, so forwarding them is
// exact. Camping::PerformCampingSkill (0x5C7420) is deliberately NOT hooked --
// its signature carries several more arguments, which would put some on the
// stack where a detour cannot forward them safely.

#include "camp_probe.h"
#include "camp_ask.h"

#include <windows.h>

#include "../../third_party/minhook/include/MinHook.h"
#include "controller.h"
#include "game_state.h"
#include "log.h"
#include "net.h"
#include "input_gate.h"
#include "resolve.h"
#include "rng_probe.h"

namespace ddc {
namespace {

constexpr ptrdiff_t kOverlayCampIntro  = 0x707FF0;
constexpr ptrdiff_t kOverlayCampSkills = 0x70A1E0;

using CampFn = void (*)(uintptr_t screen, uintptr_t display);

// THE CAMP IS A PHASE NUMBER, Raid+0x5118, and Overlay_Camp::Intro is its state
// machine, called every frame the campfire is up (decompiled 2026-09-12):
//   1  heroes sit down              -> 2 by an Intro lambda
//   2  campfire ambience; every hero draws the RULES dice   -> 3 on its own
//   3  Provisions: the MEAL          -> 4 only by the player's choice (FUN_1406FCAF0)
//   4  wait                          -> 5 on its own
//   5  Flashback::OnStartCamp        -> 6 on its own
//   6  Skills: Respite               -> 7 only by the player leaving (FUN_1406FC9D0)
//   7..9 outro; the camp end rolls the night ambush on the RULES dice
// The guest's campfire opened in step and then sat on the meal forever: the host's
// choice is a click, and clicks do not cross the wire. So the guest follows the
// host's phase at exactly the two player-driven steps, by doing what the engine's
// own lambdas do -- phase, the overlay's +0x08 flag, the engine's save -- and
// adopts the host's Rules dice where the camp rolls them.
constexpr ptrdiff_t kGlobal_Raid     = 0x118E2C8;
constexpr ptrdiff_t kRaid_CampPhase  = 0x5118;
constexpr ptrdiff_t kSaveGame        = 0x60D610;   // FUN_1405FEB80, persist.*.json
constexpr int kPhaseRolls = 2, kPhaseMeal = 3, kPhaseAfterMeal = 4;
constexpr int kPhaseSkills = 6, kPhaseLeave = 7;

// The engine's own camp start (HeroUseItem's firewood branch calls it on the
// RaidDisplay). The guest's firewood replay can fail the camp check where the host
// passed it: the check wants another room in state 3, and room states do not follow
// the host (seen 23:46: host 1 of 12, guest 0 of 12). The guest's firewood is spent
// by then either way, so only the camp start is missing.
constexpr ptrdiff_t kGlobal_RaidDisplay = 0x118E570;
constexpr ptrdiff_t kStartCamp          = 0x771F20;   // FUN_140763070(RaidDisplay*)
DWORD g_host_open_at = 0;
bool g_started_for_host = false;

// Camping::PerformCampingSkill -- void(Camp&, Party&, Loot::System&, uint performer,
// uint skill, uint target); the Skills overlay calls it as (Raid+0x5100, Raid+0x08,
// Raid+0x5140, performer, Hero+0x13AC, target). Six arguments: the detour declares all
// six, so the two stack arguments are forwarded by the compiler, not by hand.
constexpr ptrdiff_t kPerformCampingSkill = 0x5C7420;
constexpr ptrdiff_t kRaid_Camp = 0x5100, kRaid_Party = 0x08, kRaid_Loot = 0x5140;
using PerformFn = void (*)(uintptr_t camp, uintptr_t party, uintptr_t loot,
                           uint32_t performer, int32_t skill, uint32_t target);
PerformFn g_perform_original = nullptr;
constexpr int kSkillQueue = 16;
CampSkillMsg g_skill_queue[kSkillQueue] = {};
int g_skills_queued = 0;

uintptr_t g_base = 0;
int g_sent_phase = -1;              // host: last phase told to the guest
int g_host_phase = -1;              // guest: the host's phase as last heard
int32_t g_host_rules[16] = {};      // guest: the host's Rules state per phase
DWORD g_hold_since = 0;             // guest: waiting at phase 2 for the host's dice

int ReadCampPhase() {
    uintptr_t raid = 0;
    int phase = -1;
    __try {
        raid = *reinterpret_cast<uintptr_t*>(g_base + kGlobal_Raid);
        if (raid) phase = *reinterpret_cast<int*>(raid + kRaid_CampPhase);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
    return phase;
}

// What FUN_1406FCAF0 / FUN_1406FC9D0 do when the player clicks.
bool AdvanceCamp(uintptr_t screen, int to_phase, bool clear_0x24) {
    __try {
        const uintptr_t raid = *reinterpret_cast<uintptr_t*>(g_base + kGlobal_Raid);
        if (!raid || !screen) return false;
        *reinterpret_cast<int*>(raid + kRaid_CampPhase) = to_phase;
        *reinterpret_cast<uint8_t*>(screen + 0x08) = 0;
        reinterpret_cast<void (*)()>(g_base + kSaveGame)();
        if (clear_0x24) *reinterpret_cast<uint8_t*>(screen + 0x24) = 0;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void PerformDetour(uintptr_t camp, uintptr_t party, uintptr_t loot, uint32_t performer,
                   int32_t skill, uint32_t target) {
    if (CampSkillIntercept(camp - kRaid_Camp, performer, skill, target)) return;
    if (CurrentRole() == Role::Host && NetPeerConnected()) {
        CampSkillMsg m{};
        m.performer = performer;
        m.skill_id = skill;
        m.target = target;
        m.rules_state = RulesStreamState();
        SendCampSkill(m);
        Logf("camp: host used camping skill %d (hero %u on hero %u) -- telling the guest",
             skill, performer, target);
    }
    if (g_perform_original) g_perform_original(camp, party, loot, performer, skill, target);
}

// A guest's skill on the host: everything the host's own click does from here on.
void PerformForGuest(uintptr_t raid, uint32_t performer, int32_t skill, uint32_t target) {
    PerformDetour(raid + kRaid_Camp, raid + kRaid_Party, raid + kRaid_Loot, performer, skill, target);
}

// Guest, in the skills phase: run the host's skills in the order they were used.
void ApplyQueuedCampSkills() {
    if (CurrentRole() != Role::Guest || g_skills_queued == 0 || !g_perform_original) return;
    if (ReadCampPhase() != kPhaseSkills) return;
    uintptr_t raid = 0;
    __try {
        raid = *reinterpret_cast<uintptr_t*>(g_base + kGlobal_Raid);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        raid = 0;
    }
    if (!raid) return;
    for (int i = 0; i < g_skills_queued; ++i) {
        const CampSkillMsg& m = g_skill_queue[i];
        if (m.rules_state) SetRulesStreamState(m.rules_state);
        bool ok = true;
        __try {
            g_perform_original(raid + kRaid_Camp, raid + kRaid_Party, raid + kRaid_Loot,
                               m.performer, m.skill_id, m.target);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ok = false;
        }
        Logf("camp: used the host's camping skill %d (hero %u on hero %u)%s", m.skill_id,
             m.performer, m.target, ok ? "" : " -- it raised an exception");
    }
    g_skills_queued = 0;
}

// Returns false when this frame's Intro must not run yet.
bool FollowHostCamp(uintptr_t screen) {
    if (CurrentRole() != Role::Guest || !NetPeerConnected()) return true;
    const int phase = ReadCampPhase();

    if (phase == kPhaseRolls) {
        // The heroes are about to roll on the Rules dice: take the host's first.
        if (g_host_phase >= kPhaseRolls && g_host_rules[kPhaseRolls]) {
            if (SetRulesStreamState(g_host_rules[kPhaseRolls])) {
                Logf("camp: took the host's dice for the campfire rolls");
            }
            g_host_rules[kPhaseRolls] = 0;
            g_hold_since = 0;
            return true;
        }
        // NO CLOCK (2026-10-22; this rolled its own dice after 3 s, and a host
        // still choosing camping skills, or a slow connection, takes longer --
        // two different campfires, then a reload). Wait while the host is at its
        // campfire short of the rolls, or anything is still on its way from it.
        // Roll here only when the host is provably not camping: no campfire heard
        // of and nothing in flight, or the connection gone.
        if (g_host_phase < kPhaseRolls) {
            if (!NetPeerConnected()) return true;
            if (g_host_phase >= 0 || !NetLinkQuiet(0)) {
                if (!g_hold_since) {
                    g_hold_since = 1;
                    Logf("camp: waiting for the host's campfire dice");
                }
                return false;
            }
            Logf("camp: the host is not at its campfire -- rolling this side's own dice");
        }
        return true;
    }
    if (phase == kPhaseMeal && g_host_phase >= kPhaseAfterMeal) {
        if (AdvanceCamp(screen, kPhaseAfterMeal, false)) {
            Logf("camp: the host has eaten -- this side leaves the meal too "
                 "(heal and stress arrive with the party sync)");
        }
        return true;
    }
    if (phase == kPhaseSkills) ApplyQueuedCampSkills();
    if (phase == kPhaseSkills && g_host_phase >= kPhaseLeave) {
        if (g_host_rules[kPhaseLeave]) SetRulesStreamState(g_host_rules[kPhaseLeave]);
        if (AdvanceCamp(screen, kPhaseLeave, true)) {
            Logf("camp: the host is breaking camp -- this side too, with the host's dice "
                 "for the night ambush roll");
        }
        return true;
    }
    return true;
}

CampFn g_intro_original  = nullptr;
CampFn g_skills_original = nullptr;
bool g_active = false;

// OPEN and CLOSED, not "drawn this frame".
//
// Intro runs every frame the campfire is on screen, and the first version
// logged on every one of them -- hundreds of identical lines in both logs,
// drowning the camp itself. It is an edge that matters: the screen appearing,
// and the screen going away.
bool g_camp_open = false;
// Drawn since the last poll? The campfire screen draws every frame it is up.
bool g_drawn = false;
// The host's firewood was replayed here and this game's campfire will not open
// by itself (item_sync.cpp FirewoodOutcome).
bool g_firewood_no_camp = false;

void IntroDetour(uintptr_t screen, uintptr_t display) {
    g_drawn = true;
    if (CurrentRole() == Role::Host && NetPeerConnected()) {
        const int phase = ReadCampPhase();
        if (phase > 0 && phase != g_sent_phase) {
            g_sent_phase = phase;
            CampStateMsg m{};
            m.open = 1;
            m.phase = phase;
            m.rules_state = RulesStreamState();
            SendCampState(m);
        }
        if (phase == kPhaseSkills) {
            ServeCampAsks(*reinterpret_cast<uintptr_t*>(g_base + kGlobal_Raid), display, &PerformForGuest);
        }
    }
    if (g_camp_open && !FollowHostCamp(screen)) return;
    if (!g_camp_open) {
        g_camp_open = true;
        Logf("camp: the campfire screen OPENED -- role=%s, state=%d, peer=%s",
             RoleName(CurrentRole()), CurrentGameState(),
             NetPeerConnected() ? "connected" : "not connected");
    }
    if (g_intro_original) g_intro_original(screen, display);
}

void SkillsDetour(uintptr_t screen, uintptr_t display) {
    g_drawn = true;
    if (g_skills_original) g_skills_original(screen, display);
}

bool HookOne(uintptr_t fn, void* detour, void** original, const char* what) {
    if (MH_CreateHook(reinterpret_cast<void*>(fn), detour, original) != MH_OK ||
        MH_EnableHook(reinterpret_cast<void*>(fn)) != MH_OK) {
        Logf("camp probe: could not hook %s at %p", what, reinterpret_cast<void*>(fn));
        return false;
    }
    return true;
}

} // namespace

void PollCamp() {
#ifdef DDCOOP_DEV
    // [diag] test_ambush=1, on every test game: the camp end (0x7721D0) rolls against
    // ambush_camping_base_chance (rules.json, 0.33) plus the skills' effects; make it certain.
    static int certain = -1;
    if (certain < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        if (char* slash = strrchr(ini, '\\')) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        certain = GetPrivateProfileIntA("diag", "test_ambush", 0, ini) == 1;
    }
    float* chance = reinterpret_cast<float*>(g_base + 0x2ADD5EC);
    if (certain && g_base && ReadCampPhase() > 0 && *chance > 0.3f && *chance < 0.4f) {
        *chance = 1.0f;
        Logf("camp: TEST -- the night's ambush is certain");
    }
#endif
    PollCampAsk(ReadCampPhase());
    // Guest: the host is camping, and the replay of its firewood here said this
    // game's campfire will not open by itself (camp check refused, or no firewood).
    // This was "1.5 s after the host's opened" -- now it is that fact.
    if (CurrentRole() == Role::Guest && g_host_phase >= 1 && !g_camp_open &&
        !g_started_for_host && g_firewood_no_camp && ReadCampPhase() == 0) {
        g_started_for_host = true;
        g_firewood_no_camp = false;
        uintptr_t disp = 0;
        bool ok = false;
        __try {
            disp = *reinterpret_cast<uintptr_t*>(g_base + kGlobal_RaidDisplay);
            if (disp) {
                reinterpret_cast<void (*)(uintptr_t)>(g_base + kStartCamp)(disp);
                ok = true;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ok = false;
        }
        Logf("camp: the host is camping and this side's campfire did not open (the camp "
             "check disagreed) -- %s", ok ? "started this side's camp the way firewood does"
                                          : "could not start it");
    }
    if (!g_camp_open) return;
    // The campfire is over: the raid is no longer camping (Raid+0x5118 back to 0)
    // and nothing drew the campfire screen since the last poll. This was "500 ms
    // without a draw".
    const bool drawn = g_drawn;
    g_drawn = false;
    if (drawn || ReadCampPhase() != 0) return;
    g_camp_open = false;
    g_sent_phase = -1;
    g_hold_since = 0;
    Logf("camp: the campfire screen CLOSED -- role=%s", RoleName(CurrentRole()));
    if (CurrentRole() == Role::Host && NetPeerConnected()) {
        CampStateMsg m{};
        m.open = 0;
        SendCampState(m);
    }
}

// The host's campfire opened or closed.
//
// THE GUEST COULD NOT LEAVE. Camping is a screen the follower hold covers, so
// when the host finished and walked on, the guest sat at a campfire it had no
// way to close -- its clicks were being swallowed by the very hold that keeps it
// following. Nothing was wrong with the sync; the guest simply had no exit.
//
// So when the host's campfire closes, give the guest its input back for a while
// and say why. Deliberately NOT an engine call to close the screen: the camp
// screen owns supplies, buffs and stress, and driving it from outside is how a
// campfire would end up applied twice.
void CampFirewoodWillNotOpen() {
    g_firewood_no_camp = true;
    Logf("camp: the host's firewood will not open this game's campfire by itself -- "
         "it starts when the host's camp does");
}

void OnPeerCampSkill(const CampSkillMsg& m) {
    if (CurrentRole() != Role::Guest) return;
    if (g_skills_queued >= kSkillQueue) {
        Logf("camp: too many camping skills queued -- dropped skill %d", m.skill_id);
        return;
    }
    g_skill_queue[g_skills_queued++] = m;
    Logf("camp: the host used camping skill %d (hero %u on hero %u) -- queued for our "
         "skills phase", m.skill_id, m.performer, m.target);
}

void OnPeerCampState(const CampStateMsg& m) {
    if (CurrentRole() != Role::Guest) return;
    if (m.open) {
        if (g_host_phase < 0) {
            Logf("camp: the host has opened the campfire");
            g_host_open_at = GetTickCount();
            g_started_for_host = false;
        }
        if (m.phase >= 0 && m.phase < 16) {
            g_host_rules[m.phase] = m.rules_state;
            if (m.phase != g_host_phase) Logf("camp: the host's campfire is at phase %d", m.phase);
            g_host_phase = m.phase;
        }
        return;
    }
    g_host_phase = -1;
    g_firewood_no_camp = false;
    for (auto& r : g_host_rules) r = 0;
    g_skills_queued = 0;
    Logf("camp: the host has left the campfire -- your input is released so you can "
         "close yours too (it goes back on its own)");
    ReleaseGuestInput();
}

bool InstallCampProbe(const Resolver& res, int enabled) {
    if (!enabled) return false;
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) {
        Logf("camp probe: MH_Initialize failed (%d)", static_cast<int>(init));
        return false;
    }
    const uintptr_t base = res.module_base();
    g_base = base;

    void* o = nullptr;
    if (HookOne(base + kOverlayCampIntro, reinterpret_cast<void*>(&IntroDetour), &o,
                "Overlay_Camp::Intro")) {
        g_intro_original = reinterpret_cast<CampFn>(o);
        g_active = true;
    }
    o = nullptr;
    if (HookOne(base + kOverlayCampSkills, reinterpret_cast<void*>(&SkillsDetour), &o,
                "Overlay_Camp::Skills")) {
        g_skills_original = reinterpret_cast<CampFn>(o);
    }

    o = nullptr;
    if (HookOne(base + kPerformCampingSkill, reinterpret_cast<void*>(&PerformDetour), &o,
                "Camping::PerformCampingSkill")) {
        g_perform_original = reinterpret_cast<PerformFn>(o);
    }

    if (g_active) {
        Logf("camp probe ON  Overlay_Camp::Intro rva=0x%llX -- reports whether the "
             "campfire opens on each side, and changes nothing",
             static_cast<unsigned long long>(kOverlayCampIntro));
    }
    return g_active;
}

} // namespace ddc
