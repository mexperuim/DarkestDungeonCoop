// battle_probe.cpp -- read the battle, verify the offsets, change nothing.
//
// Hooks Battle::GetMonsterAISelectSkill, which the engine calls once per monster
// turn to ask "which skill should this one use?". That single function hands us
// everything the controller layer needs:
//
//   * the Battle instance
//   * which actor is currently taking its turn
//   * that actor's skill list
//
// and it is also the injection seam for monster control, because of this branch
// at the top of it:
//
//     if (this->useParkedSkill_0x1EB) return actor->parkedSkill_0x8E0;
//
// Set those two fields and the engine performs our skill instead of the AI's.
// This file deliberately only *reads* them. Proving the offsets are right comes
// before writing through them -- the offsets moved between game builds once
// already, and a wrong one here means writing a pointer into the middle of some
// other object.
//
// Located by the string anchor "MonsterAI: Invalid bonus initiative combat
// skill id override for monster: %s\n", which is referenced only from this
// function.

#include "append.h"
#include "mem.h"
#include "battle_probe.h"
#include "turn_dice_sync.h"
#include "load_memory.h"
#include "ini_gate.h"
#include "seats.h"
#include "initiative_sync.h"
#include "resolve_sync.h"
#include "hero_ai.h"
#include "resync.h"
#include "coop_slots.h"
#include "join.h"
#include "game_state.h"
#include "window_label.h"

#include <windows.h>
#include <climits>
#include <cstring>

#include "../../third_party/minhook/include/MinHook.h"
#include "action.h"
#include "sync_barrier.h"
#include "controller.h"
#include "guid_map.h"
#include "target_probe.h"
#include "dd_offsets.h"
#include "desync.h"
#include "item_sync.h"
#include "log.h"
#include "retreat_probe.h"
#include "monster_control.h"
#include "monster_prompt.h"
#include "monster_view.h"
#include "frame_hook.h"
#include "hero_ui_guard.h"
#include "hover_probe.h"
#include "player_monster.h"
#include "net.h"
#include "brain_cooldowns.h"
#include "hero_say.h"
#include "resolve.h"
#include "rng_probe.h"
#include "rtti.h"

namespace ddc {
using namespace off;   // dd_offsets.h
namespace {

constexpr const char* kDoAttackAnchor = "target1_defending_area_pos_offset_x";
constexpr const char* kAnchor =
    "MonsterAI: Invalid bonus initiative combat skill id override for monster: %s\n";

using GetMonsterSkillFn = uintptr_t(*)(uintptr_t battle);

GetMonsterSkillFn g_original = nullptr;
unsigned long g_calls = 0;
uintptr_t g_last_battle = 0;

// Battle state name table: an array of const char* whose first entry is
// "bs_none". Found at runtime by locating that string and then the pointer slot
// holding it, so it survives a game patch.
const char** g_state_names = nullptr;

// The two states where the engine is waiting for a decision. Resolved by name
// at install time; -1 until then, which makes the gate inert rather than
// guessing.
int g_state_select_skill = -1;
int g_state_select_targets = -1;
int g_state_turn_start = -1;
// The point in a fight where the actor array is populated and ordered. Before
// this the Battle exists but has nobody in it.
int g_state_roll_initiative = -1;
// The monster whose CURRENT turn has already consumed the player's answer. The
// engine stays in selection for a moment after the answer is parked (target
// selection, then the skill runs), and without this the question reopened for
// the same monster 4 ms after it was answered -- a question the player had
// just closed, whose second answer then waited in the queue and steered that
// monster's NEXT turn. Cleared when the turn ends (bs_after_turn) or another
// actor is acting.
unsigned g_answered_guid = 0;
// [diag] fight_item: the host has used its test item in this fight.
bool g_fight_item_used = false;
ControllerTable g_controllers;
const RttiIndex* g_rtti = nullptr;
// INT_MIN, not -1: a wrong offset can legitimately read -1, and that would
// collide with the 'nothing seen yet' value and silently suppress all output.
int g_last_state = INT_MIN;

// -1 = observe only. >= 0 forces that skill index on every monster turn.
int g_force_skill_index = -1;

// Milliseconds the host waits for the guest's decision. 0 disables the gate.
int g_gate_ms = 0;

// Decisions executed in this battle, counted from 1. Both machines run the same
// sequence, so it doubles as the shared clock that tells a stale action from a
// future one. Declared up here because the turn gate reads it before the
// execution seam that increments it.
unsigned long g_doattack_calls = 0;
unsigned long g_battle_start_clock = 0;
bool g_clock_adopted = false;
bool g_joining_fight = false;

// A LOADED FIGHT RESUMES A TURN BACK FOR EVERY UNIT THAT DIED EARLIER IN THE ROUND.
//
// The engine's own doing: the live turn list keeps a dead unit's place until the round ends, the
// saved one does not, and the saved turn number is moved down twice for it. In single player that
// is a free extra turn after a reload. Here it is two games on different turns, and reloading again
// loads the same thing.
//
// So the host says which place the save's last finished turn really has, counted over living units
// (the only ones a loaded list holds), and the guest puts its turn number there while the loaded
// fight is still at its first state -- the point the engine's loader wrote it, with the value it
// should have written.
// Host: the engine index of the unit whose turn the last bs_save closed, and whether a new round's
// order has been rolled since.
bool g_save_seen = false;
unsigned g_save_turn_index = 0;
bool g_roll_since_save = false;
// Guest: the place the host named for the fight about to be loaded / being loaded.
int g_join_turn_place = kFightTurnNone;
int g_apply_turn_place = kFightTurnNone;

// Is a fight actually running? Set by the frame poll, which already has to
// decide this to tell a live Battle from the idle one the holder always holds.
bool g_battle_live = false;
// Fights this game has begun (a reload of the same fight is a new one): the stall
// watch waits for the next one after asking the host for the fight.
unsigned long g_battle_gen = 0;
// What is stuck right now, for the panel (see WatchForStall).
char g_stall_text[160] = "";
// The outcome of a decision is checked once its effects have LANDED. Damage and
// heals are applied in bs_after_turn_damage_heal, well after the skill call
// returns -- so checking right after the call compared HP from before the
// action, and a heal's one-point gap only surfaced (and was corrected) one
// action late. Both sides now check at bs_prepare_next_turn instead.
bool g_outcome_pending = false;
uint32_t g_outcome_seq = 0;
bool g_stats_dumped_this_battle = false;
bool g_battle_dumped_this_battle = false;

// Every numeric-looking field of each hero, once per fight, on both sides.
// Damage and heals keep coming out exactly one point lower on the guest with
// identical rolls and identical trinkets -- a modifier present on one side
// only. Diffing host and guest for the same hero names the field.
bool ReadU32(uintptr_t a, uint32_t* v) {
    __try {
        *v = *reinterpret_cast<volatile uint32_t*>(a);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The battle object at state 4 (created, screen transition not started).
// A hallway fight surprised one side and not the other while the battle RNG
// was identical at bs_before_surprise, so the outcome is decided at creation
// and stored on the battle. Dumping it on both sides at this point shows the
// byte; nonzero 16-byte rows only.
// WHO IS SURPRISED IS DECIDED WHILE THE BATTLE IS BUILT, ON EACH SIDE.
//
// Battle+0x12C (Raid+0x49C4) is what RaidDisplay::UpdateBattleState reads at
// bs_before_surprise: 1 the party is surprised (its heroes are shuffled, on the
// battle RNG), 2 the monsters are, 0 nobody. The two games filled it in
// independently and disagreed -- 2 on the host, 1 on the guest with identical
// dice -- so the guest shuffled its party and every turn after that diverged.
// The host's value is the one that counts: it sends it at bs_after_create_wait_
// for_transition (4), and the guest writes it into its own battle before state 7
// reads it. A guest that is there first waits for it (WaitForHostSurprise): the
// screen transition is no guarantee, a host that loads for two seconds is behind.
int g_host_surprise = -1;
bool g_surprise_settled = false;      // this fight has had the host's value, or none is coming
// The host has been seen in the fight this value is for. Once it is seen out of
// it again the value is for a fight that is over, and is dropped -- it used to be
// dropped after 30 s, whatever had happened.
bool g_host_surprise_seen_fight = false;

const char* SurpriseName(int v) {
    switch (v) {
    case 0: return "nobody surprised";
    case 1: return "the party surprised";
    case 2: return "the monsters surprised";
    default: return "unknown";
    }
}

// Guest, before the engine works on bs_before_surprise: until the host's value is here, or the
// host's own reports prove it never will be (out of the fight, or already in a turn of it with
// nothing in flight). The same rule as the round's dice (initiative_sync.cpp).
void WaitForHostSurprise() {
    g_surprise_settled = true;
    if (g_host_surprise >= 0) return;
    const DWORD start = GetTickCount();
    while (g_host_surprise < 0 && PeerInBattle() && NetPeerConnected()) {
        NetPoll();
        GameStateMsg host{};
        if (g_host_surprise < 0 && PeerGameState(&host) && host.turn != kTurnBusy && NetLinkQuiet(0)) break;
        PumpMessages();
        Sleep(1);
    }
    Logf("surprise: this game was at the surprise check first -- waited %lums for the host's value%s",
         GetTickCount() - start, g_host_surprise < 0 ? ", which is not coming" : "");
}

void ApplyHostSurprise(uintptr_t battle, int state) {
    if (CurrentRole() != Role::Guest) return;
    if (state == 7 && !g_surprise_settled) WaitForHostSurprise();
    if (g_host_surprise < 0) return;
    uint32_t raw = 0xFFFFFFFFu;
    ReadU32(battle + kBattle_Surprise, &raw);
    const int ours = static_cast<int>(raw);
    if (state >= 1 && state <= 7) {        // 7: seen here before the engine works on it
        g_surprise_settled = true;
        if (ours != g_host_surprise) {
            __try {
                *reinterpret_cast<volatile int*>(battle + kBattle_Surprise) = g_host_surprise;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                Logf("surprise: could not write the host's value");
            }
            Logf("surprise: the host's battle has %s, ours had %s -- using the host's",
                 SurpriseName(g_host_surprise), SurpriseName(ours));
        } else {
            Logf("surprise: same as the host (%s)", SurpriseName(ours));
        }
        g_host_surprise = -1;
    } else if (state > 7) {
        if (ours != g_host_surprise) {
            Logf("surprise: the host's value (%s) arrived after this battle's surprise "
                 "check (ours: %s) -- this fight may disagree", SurpriseName(g_host_surprise),
                 SurpriseName(ours));
        }
        g_host_surprise = -1;
    }
}

void DumpBattleObject() {
    const uintptr_t b = CurrentBattle();
    if (!b) return;
    for (uint32_t o = 0; o < 0x900; o += 16) {
        uint32_t w[4] = {};
        bool any = false;
        for (int k = 0; k < 4; ++k) {
            ReadU32(b + o + static_cast<uint32_t>(k) * 4, &w[k]);
            any = any || w[k] != 0;
        }
        if (any) LogV("BATTLE@4 +0x%03X %08X %08X %08X %08X", o, w[0], w[1], w[2], w[3]);
    }
}

void DumpHeroStats() {
    for (int i = 0; i < g_controllers.count(); ++i) {
        const ActorSlot& c = g_controllers.slots()[i];
        if (!c.is_hero) continue;
        char line[512] = {};
        int w = 0, n = 0;
        for (uint32_t o = 0; o < 0x1680; o += 4) {
            uint32_t v = 0;
            if (!ReadU32(c.actor + o, &v) || v == 0) continue;
            float f = 0.0f;
            memcpy(&f, &v, sizeof(f));
            const bool is_int = v < 100000u;
            const bool is_float = !is_int && f == f && ((f > 0.001f && f < 100000.0f) ||
                                                        (f < -0.001f && f > -100000.0f));
            if (!is_int && !is_float) continue;
            w += is_int ? sprintf_s(line + w, sizeof(line) - static_cast<size_t>(w), " %X=%u", o, v)
                        : sprintf_s(line + w, sizeof(line) - static_cast<size_t>(w), " %X=%.3f", o, f);
            if (++n == 10) {
                LogV("STATS guid=%u%s", c.guid, line);
                w = 0; n = 0; line[0] = 0;
            }
        }
        if (n) LogV("STATS guid=%u%s", c.guid, line);
    }
}
bool g_named_this_battle = false;

// The module base, so the engine's battle global can be read.
uintptr_t g_module_base = 0;

// The rank player 2 picked for the monster acting right now, or -1. Read by the
// target probe on the selector call that immediately follows the skill choice.
int g_player_target_rank = -1;
bool g_player_target_ally = false;   // that rank is on the actor's own side

// Whether the guest actually plays the host's hero decisions, or only reports
// what it would do. Kept switchable: substituting is the first time a hero turn
// is driven by the other machine, and being able to fall back to observing
// without a rebuild is worth one ini key.
bool g_hero_substitute = false;

// TESTED AND FALSE: returning null from the skill selector does NOT make the
// engine idle and ask again. It PASSES THE TURN.
//
//     11:18:10.097  returning null ... (idle call #1)
//     11:18:10.101  state -> bs_after_turn (34)
//
// One call, then straight to after_turn. The reasoning that led here was that a
// hero waiting on a click must produce a null skill and therefore null must mean
// "not ready" -- but heroes evidently never reach the selector until a choice
// exists, so the state machine is held somewhere EARLIER. The dispatcher's null
// branch means "this actor does nothing", not "ask me again".
//
// Kept as a flag so the finding is not re-derived; it must stay off.
bool g_nonblocking = false;
unsigned long g_idle_calls = 0;
int g_force_target_index = -1;

struct SkillList {
    uintptr_t begin = 0;
    int count = 0;
};

// The same walk without any logging.
//
// The overlay refreshes every monster's skills each turn, and routing that
// through the verbose dump would bury the log in the very detail the panel now
// exists to replace.
SkillList SkillListOf(uintptr_t actor) {
    SkillList out;
    uintptr_t vtbl = 0;
    if (!SafeRead(actor, &vtbl) || !vtbl) return out;

    uintptr_t get_defn = 0;
    if (!SafeRead(vtbl + off::kActorVtbl_GetDefinition * 8, &get_defn) || !get_defn) return out;

    uintptr_t defn = 0;
    __try {
        defn = reinterpret_cast<uintptr_t(*)(uintptr_t)>(get_defn)(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return out;
    }

    uintptr_t cls = 0;
    if (!SafeRead(defn + off::kDefn_Class, &cls) || !cls) return out;

    uintptr_t begin = 0, end = 0;
    if (!SafeRead(cls + off::kClass_SkillBegin, &begin)) return out;
    if (!SafeRead(cls + off::kClass_SkillEnd, &end)) return out;
    if (!begin || end <= begin) return out;

    out.begin = begin;
    out.count = static_cast<int>((end - begin) / off::kSkillStride);
    return out;
}

// Walk actor -> definition -> class -> skill array, exactly as the engine does.
SkillList DumpActorSkills(uintptr_t actor) {
    SkillList out;
    uintptr_t vtbl = 0;
    if (!SafeRead(actor, &vtbl) || !vtbl) return out;

    uintptr_t get_defn = 0;
    if (!SafeRead(vtbl + off::kActorVtbl_GetDefinition * 8, &get_defn) || !get_defn) return out;

    uintptr_t defn = 0;
    __try {
        defn = reinterpret_cast<uintptr_t(*)(uintptr_t)>(get_defn)(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("      (definition call faulted)");
        return out;
    }

    uintptr_t cls = 0;
    if (!SafeRead(defn + off::kDefn_Class, &cls) || !cls) {
        Logf("      defn=%p  class unreadable", reinterpret_cast<void*>(defn));
        return out;
    }

    uintptr_t begin = 0, end = 0;
    SafeRead(cls + off::kClass_SkillBegin, &begin);
    SafeRead(cls + off::kClass_SkillEnd, &end);
    const size_t n = off::SkillCount(begin, end);

    // The class name sits just after the class pointer in the decompilation
    // ("...for monster: %s" is passed lVar1 + 8).
    char name[64] = {};
    const char* np = reinterpret_cast<const char*>(cls + 8);
    if (!IsBadReadPtr(np, 1)) {
        for (size_t i = 0; i < sizeof(name) - 1 && np[i] >= 0x20 && np[i] < 0x7F; ++i) {
            name[i] = np[i];
        }
    }

    unsigned actor_rank = 0;
    SafeRead(actor + off::kActor_RankMask, &actor_rank);
    Logf("      defn=%p class=%p name=\"%s\"  skills=%zu  actorRankMask[0x1088]=0x%X",
         reinterpret_cast<void*>(defn), reinterpret_cast<void*>(cls), name, n, actor_rank);

    for (size_t i = 0; i < n && i < 12; ++i) {
        const uintptr_t skill = begin + i * off::kSkillStride;
        int id = 0;
        char needs_targets = 0;
        unsigned launch = 0;
        SafeRead(skill + off::kSkill_Id, &id);
        SafeRead(skill + off::kSkill_NeedsTargets, &needs_targets);
        SafeRead(skill + off::kSkill_LaunchRankMask, &launch);
        const bool legal_rank = (launch & actor_rank) != 0;
        Logf("        [%zu] skill=%p id=%d needs_targets=%d launchMask[0x3A4]=0x%X  %s", i,
             reinterpret_cast<void*>(skill), id, static_cast<int>(needs_targets), launch,
             legal_rank ? "<- legal from this rank" : "(illegal from this rank?)");

        // The monster brain's target desires produced no candidates yet the
        // monster still attacks, so the target must come from a fallback driven
        // by the skill itself. Dump the neighbourhood of the launch mask to find
        // the target mask empirically rather than guessing an offset.
        char line[160];
        int w = 0;
        for (int b = 0x398; b <= 0x3BC && w < 130; b += 4) {
            unsigned v = 0;
            SafeRead(skill + b, &v);
            w = AppendF(line, sizeof(line), w, "%03X=%08X ", b, v);
        }
        Logf("             %s", line);
    }

    out.begin = begin;
    out.count = static_cast<int>(n);
    return out;
}

// THE FIGHT STANDS STILL WHILE A PLAYER LOADS IT -- every turn, not only the ones that wait for a
// click.
//
// The sync barrier holds INPUT. That stops this player's own units, but not the monsters the game
// plays, nor the loading player's own units (decided here while it is away). Were those played, the
// returning player would load a fight that is already several actions old. Every turn's choice
// comes through one of the two selectors below, so that is where it waits: until everyone has
// arrived, the loading player is gone, or F10 (the same three events that end the hold).
//
// ON EVERY MACHINE: a guest holds when the host says it is holding (GameStateMsg.held). Otherwise a
// guest whose turn it is could still decide, and the player coming back would never see that
// decision.
bool g_turn_held = false;
// The unit one of the engine's two selectors is choosing for, and the action count
// it was asked at: from here that turn is on its way (see BattleStandsStill).
unsigned g_selector_guid = 0;
unsigned long g_selector_clock = 0;

void HoldTurnWhileLoading() {
    if (CurrentRole() == Role::None || !BarrierHolding()) return;
    Logf("battle: this turn waits where it is -- %s", BarrierReason());
    g_turn_held = true;
    // Not for a game that has itself been told to reload: the host holds until it
    // is back, and the reload starts from the frame this would keep from running.
    while (BarrierHolding() && !RejoinPending()) {
        NetPoll();
        PollGameState();
        PollResync();          // the save goes out from here: the frame is not running
        // The game's own event loop is not running either, so the key that stops
        // the wait is read in here.
        BarrierPumpBlocked();
        PumpMessages();
        PumpOverlayFrame();
        Sleep(1);
    }
    g_turn_held = false;
    Logf("battle: the turn goes on");
}

uintptr_t Detour(uintptr_t battle) {
    ++g_calls;
    g_last_battle = battle;

    unsigned index = 0;
    uintptr_t actors = 0;
    char parked_flag = 0;
    SafeRead(battle + off::kBattle_CurrentActorIndex, &index);
    SafeRead(battle + off::kBattle_ActorArray, &actors);
    SafeRead(battle + off::kBattle_UseParkedSkill, &parked_flag);

    uintptr_t actor = 0;
    if (actors) {
        SafeRead(actors + index * off::kBattleActorEntryStride, &actor);
    }

    uintptr_t parked = 0;
    if (actor) SafeRead(actor + off::kActor_ParkedSkill, &parked);

    LogV("MonsterAI turn #%lu  battle=%p  actorIndex=%u  actor=%p  useParked[0x1EB]=%d  parked[0x8E0]=%p",
         g_calls, reinterpret_cast<void*>(battle), index, reinterpret_cast<void*>(actor),
         static_cast<int>(parked_flag), reinterpret_cast<void*>(parked));

    const SkillList skills = actor ? DumpActorSkills(actor) : SkillList{};

    // --- monster control -----------------------------------------------
    // The engine's own override is:
    //     if (this->useParkedSkill_0x1EB) return actor->parkedSkill_0x8E0;
    // i.e. an early return with no side effects. So we do not need to write
    // either field: returning the skill pointer ourselves is behaviourally
    // identical to the path the game already has, and touches no game memory
    // at all. A wrong offset can then only produce a wrong skill, never a
    // corrupted object.
    //
    // Three things can decide the skill, in priority order:
    //   1. an action that arrived from the guest  (host only)
    //   2. the ini's forced index                 (testing)
    //   3. the engine's own brain
    // and whatever wins, the GUEST stages it for sending once the target is
    // known. That staging is what turns a local decision into a remote one.
    const unsigned guid = actor ? ActorGuid(actor) : 0;

    // The turn gate. Every monster is REMOTE on the host, so the host must not
    // decide this turn itself -- it must wait for the guest's decision. Without
    // this the first test desynced on turn one: the host reached the Bone
    // Soldier before the guest had chosen anything and used its own brain.
    //
    // This stalls the calling thread on purpose. It is the one place in the mod
    // that is allowed to, because a turn cannot proceed without the decision
    // that defines it; everything else stays non-blocking.
    // Build the table before ANY ownership question is asked.
    //
    // This lived inside the monster-control block below, which is too late: the
    // turn gate runs first and makes its own ownership check, so on the first
    // monster turn of a battle it saw an empty table, could not tell the actor
    // was the other player's, and let the host act on its own AI. Decision #1
    // then diverged completely -- different skill, different targets, different
    // RNG -- before a single action had crossed.
    //
    // Third time this same "table too young" fault has bitten. Ownership is now
    // established once, at the top, for everything that follows.
    if (g_controllers.count() == 0 && g_rtti && battle) {
        g_controllers.Build(battle, *g_rtti);
    }
    HoldTurnWhileLoading();
    g_selector_guid = guid;
    g_selector_clock = g_doattack_calls;

    // Wait only for an actor THIS side does not own.
    //
    // This used to wait unconditionally, which was harmless only because
    // WaitForRemoteAction itself bailed out for anything but the host. Making
    // the gate symmetric removed that bail-out and left this unguarded, so the
    // guest began blocking 15s on its OWN monsters -- the ones it commands and
    // whose decisions it produces itself. Its actions then reached the host
    // late, so the host stalled too, and both games froze and resumed together
    // on the timeout.
    //
    // Ownership is the correct condition, not role. A side waits for what the
    // other player commands and never for itself.
    if (g_gate_ms > 0 && skills.count > 0) {
        const ActorSlot* slot = (g_controllers.count() > 0)
            ? g_controllers.ByActor(actor) : nullptr;
        // ...and only if the other side is actually in this fight.
        //
        // Declining the player-control claim correctly sends an unanswerable
        // turn down the AI path -- and the AI path then blocked here for exactly
        // the same reason, because "this actor is Remote" was taken to mean "a
        // decision is coming". It is not: the peer has to be in the battle to
        // produce one. A spectating guest froze the host just as thoroughly
        // through this gate as through the claim.
        // A monster with nothing usable passes on BOTH machines through the AI
        // (see MonsterHasUsableSkill), so there is no decision to wait for.
        if (slot && slot->controller == Controller::Remote && SeatMayAnswer(*slot) &&
            MonsterHasUsableSkill(battle, actor)) {
            SetExpectedSeq(static_cast<uint32_t>(g_doattack_calls + 1));
            WaitForRemoteAction(guid);
        }
    }

    // Player 2 commands the monsters this side owns.
    //
    // Sits ahead of the remote-action path deliberately: a monster is either
    // ours to command or theirs to send us, never both, and the controller table
    // already says which.
    if (MonsterControlEnabled() && skills.count > 0 && MonsterHasUsableSkill(battle, actor)) {
        const ActorSlot* mine = (g_controllers.count() > 0)
            ? g_controllers.ByActor(actor) : nullptr;
        if (mine && mine->controller == Controller::Local) {
            DumpActorSkills(actor);            // full detail still goes to the log

            // Legality is (skill launch mask & the rank the actor occupies) --
            // the same test the engine applies, and the reason a wrongly chosen
            // skill silently does nothing.
            unsigned legal_mask = 0;
            for (int i = 0; i < skills.count && i < 32; ++i) {
                unsigned lm = 0;
                const uintptr_t sk = skills.begin + static_cast<size_t>(i) * off::kSkillStride;
                if (SafeRead(sk + off::kSkill_LaunchRankMask, &lm) &&
                    (lm & mine->rank_mask)) {
                    legal_mask |= (1u << i);
                }
            }

            // Not answered ahead of time: this turn did not wait in the engine's
            // skill selection, so ask here, through the panel, for as long as it
            // takes (monster_control.cpp WaitForPanelAnswer -- this was the old
            // keyboard prompt and its two 60 s limits, the "2 minute freeze").
            if (!HasQueuedDecision(guid)) {
                Logf("      %s's turn reached the game's own chooser instead of waiting "
                     "with the game running -- asking here", mine->name);
                WaitForPanelAnswer(guid, mine->name, skills.count, legal_mask);
            }

            int pre_skill = -1, pre_rank = -1;
            bool pre_ally = false;
            if (TakeQueuedDecision(guid, &pre_skill, &pre_rank, &pre_ally)) {
                if (pre_skill >= 0 && pre_skill < skills.count) {
                    g_idle_calls = 0;
                    const uintptr_t picked =
                        skills.begin + static_cast<size_t>(pre_skill) * off::kSkillStride;
                    g_player_target_rank = pre_rank;
                    g_player_target_ally = pre_rank >= 0 && pre_ally;
                    Logf("      PLAYER (chosen in the panel) skill %d for %s -> %p, target rank %d",
                         pre_skill + 1, mine->name, reinterpret_cast<void*>(picked),
                         pre_rank + 1);
                    return picked;
                }
                // "Let the game choose" or "pass": the game's own brain plays it
                // below, on this machine, and the decision crosses as usual.
                Logf("      %s: the game chooses this turn, as the player asked", mine->name);
            }
        }
    }

    int32_t remote_id = 0;
    if (skills.count > 0 && TakeRemoteSkill(guid, &remote_id)) {
        // Find the skill by ID rather than trusting a position. An index only
        // means anything relative to an array, and the two machines have to
        // agree on that array; an id is the skill's own identity and was
        // verified stable across processes.
        uintptr_t forced = 0;
        for (int i = 0; i < skills.count; ++i) {
            const uintptr_t cand = skills.begin + static_cast<size_t>(i) * off::kSkillStride;
            int32_t id = 0;
            if (SafeRead(cand + off::kSkill_Id, &id) && id == remote_id) { forced = cand; break; }
        }
        const uintptr_t would_be = g_original ? g_original(battle) : 0;
        if (!forced) {
            // Do NOT substitute a wrong skill: falling back to the local brain
            // desyncs one turn, whereas guessing an index makes the actor do
            // something neither player chose.
            Logf("      REMOTE ACTION: guid=%u wants skillId=%d but this actor has no "
                 "such skill -- falling back to the local brain", guid, remote_id);
            return would_be;
        }
        Logf("      REMOTE ACTION: guid=%u wants skillId=%d -> %p (our own brain wanted %p)",
             guid, remote_id, reinterpret_cast<void*>(forced),
             reinterpret_cast<void*>(would_be));
        return forced;
    }

    if (g_force_skill_index >= 0 && skills.count > 0) {
        const int want = g_force_skill_index < skills.count ? g_force_skill_index
                                                            : skills.count - 1;
        const uintptr_t forced = skills.begin + static_cast<size_t>(want) * off::kSkillStride;
        const uintptr_t would_be = g_original ? g_original(battle) : 0;
        Logf("      OVERRIDE: engine wanted %p (index %d), forcing index %d -> %p",
             reinterpret_cast<void*>(would_be),
             would_be >= skills.begin
                 ? static_cast<int>((would_be - skills.begin) / off::kSkillStride) : -1,
             want, reinterpret_cast<void*>(forced));
        return forced;
    }

    const uintptr_t chosen = g_original ? g_original(battle) : 0;
    const int chosen_index = (chosen && chosen >= skills.begin && skills.count)
        ? static_cast<int>((chosen - skills.begin) / off::kSkillStride) : -1;
    Logf("      engine chose skill=%p (index %d)", reinterpret_cast<void*>(chosen),
         chosen_index);
    return chosen;
}

// --- the hero seam ---------------------------------------------------------
//
// Battle::GetNetworkAISelectSkill(bool&) is the HERO-side counterpart of the
// monster selector, and it carries the identical early return:
//
//     if (this->useParkedSkill_0x1EB) return actor->parkedSkill_0x8E0;
//
// -- same flag, same field, same side-effect-free shape. So if heroes actually
// route through it, the hero seam is the monster seam with a different hook,
// and nothing new has to be invented or written to game memory.
//
// WHETHER they route through it is the open question this hook answers. The
// name says "Network", and every write of the 0x1EB flag in the binary is
// guarded by Battle+0x1EC, which also gates MultiplayerPartyRetreat -- so the
// flag looks like a multiplayer-only path, and setting that flag standalone is
// what crashed the game once already. Observe first: log every call, forward
// untouched, and see whether a hero turn ever reaches here.

// The hero autobattle selector -- FUN_14059dfc0, unnamed in the binary.
//
// The skill-selection dispatcher picks between three sources, and the hero one
// is NOT either named selector:
//
//     if (autobattle_global == 0) {
//         if (battle->skillIdOverride == -1) skill = actor->parked_0x8E0;
//         else                               skill = actor->SkillById(...);
//     } else {
//         skill = FUN_14059dfc0(battle, 1);      <-- heroes under autobattle
//     }
//
// It takes (battle, char) and returns ActorCombatSkill*, so it is the same
// substitution shape as GetMonsterAISelectSkill: let it run, return something
// else, write nothing.
using AutoSelectFn = uintptr_t (*)(uintptr_t battle, char flag);
AutoSelectFn g_auto_original = nullptr;
unsigned long g_auto_calls = 0;

// --- the complete decision: actor + skill + TARGETS ------------------------
//
// Battle::Actor_DoAttackSkill(Actor*, ActorCombatSkill const*,
//                             std::vector<Actor*> const&)
//
// Signature recovered from lambda RTTI; the method itself is unnamed in the
// binary and was located at rva 0x5BBDD0 from the cluster that constructs its
// six lambdas.
//
// WHY HERE, rather than chasing where a hero's target comes from. The existing
// target probe hooks the MONSTER brain's selector, which a player's click never
// reaches. Walking up from this function's one caller showed the caller does not
// build the vector either -- it receives it -- so the origin is further up still.
// But it does not matter where the vector is BUILT: this is where it is USED, it
// arrives complete, and it arrives for heroes and monsters alike. One hook, the
// whole decision, both sides.
//
// Targets are Actor POINTERS here, not the 0-based ranks the monster selector
// returns. Pointers mean nothing on the other machine, so each is resolved
// through the controller table to a guid before it could go on the wire.
using DoAttackSkillFn = void (*)(uintptr_t battle, uintptr_t actor, uintptr_t skill,
                                 uintptr_t* targets);
DoAttackSkillFn g_doattack_original = nullptr;

// Where does a CORPSE live?
//
// A corpse is targetable, carries the dead actor's guid, and is NOT in the
// battle actor array -- so a corpse target cannot be resolved by guid on the
// other machine. The receiving side keeps whatever its own engine chose, kills
// something different, and every rank behind it shifts. That is the "attacking a
// corpse desyncs" report, and the detector showed exactly that: the whole
// monster line one position apart.
//
// Fixing it properly means finding the list corpses ARE in. This looks for the
// pointer the way the actor array was originally found: scan the Battle object
// for it directly, then one level of indirection for a vector holding it. Logged
// once, so a single corpse attack answers the question.
void ProbeCorpseLocation(uintptr_t battle, uintptr_t corpse) {
    static bool done = false;
    if (done || !battle || !corpse) return;
    done = true;

    Logf("CORPSE PROBE: looking for %p inside battle %p",
         reinterpret_cast<void*>(corpse), reinterpret_cast<void*>(battle));

    int hits = 0;
    for (ptrdiff_t off = 0; off < 0x800; off += 8) {
        uintptr_t v = 0;
        if (!SafeRead(battle + off, &v)) continue;
        if (v == corpse) {
            Logf("   held DIRECTLY at battle+0x%llX",
                 static_cast<unsigned long long>(off));
            ++hits;
            continue;
        }
        if (!v || v < 0x10000) continue;
        uintptr_t end = 0;
        if (!SafeRead(battle + off + 8, &end)) continue;
        if (end <= v || (end - v) > 0x400) continue;
        for (uintptr_t q = v; q < end; q += 8) {
            uintptr_t e = 0;
            if (SafeRead(q, &e) && e == corpse) {
                Logf("   held in a VECTOR at battle+0x%llX (element %llu of %llu)",
                     static_cast<unsigned long long>(off),
                     static_cast<unsigned long long>((q - v) / 8),
                     static_cast<unsigned long long>((end - v) / 8));
                ++hits;
                break;
            }
        }
    }
    if (!hits) {
        Logf("   NOT found in battle+0..0x800 -- corpses live elsewhere");
    }
}

void LogDecision(uintptr_t battle, const char* kind, uintptr_t actor, uintptr_t skill,
                 uintptr_t* targets) {
    ++g_doattack_calls;
    // Both machines execute the same decisions in the same order, so this
    // counter is a clock they share. It is what lets a stale action be told
    // apart from a future one.
    SetExpectedSeq(static_cast<uint32_t>(g_doattack_calls));

    // The decision carries the battle, so use it. g_last_battle is set by the
    // MONSTER hook, which means it is still null before the first monster turn
    // -- so the on-demand rebuild could not run for a party-wide skill cast on
    // turn one, and the caster's own is_hero came back unknown. is_hero decides
    // OWNERSHIP, so "unknown" there is not a cosmetic gap.
    if (battle && !g_last_battle) g_last_battle = battle;

    int skill_id = 0;
    const bool got_id = skill && SafeRead(skill + off::kSkill_Id, &skill_id);

    // Build the table on demand if this decision arrives before one exists.
    //
    // It was only ever rebuilt at bs_turn_select_skill / bs_turn_select_targets,
    // so the first decision of a battle -- a party-wide effect that fires before
    // any turn is selected -- resolved to "not in table" with four
    // unknown(guid=0) targets. Every guid on the wire comes from this table, so
    // an unresolved actor is not a cosmetic logging gap: it is a decision that
    // could not be transmitted.
    const uintptr_t b = battle ? battle : g_last_battle;
    if (g_controllers.count() == 0 && g_rtti && b) {
        // Says so out loud, because this path only runs when a decision beats
        // the first turn selection -- which depends on initiative and cannot be
        // reproduced on demand. Logging it means the next run that happens to
        // hit the ordering proves the fix instead of needing a lucky repro.
        const bool ok = g_controllers.Build(b, *g_rtti);
        if (ok) { GuidMapObserveLocal(g_controllers); GuidMapSendIfHost(g_controllers); }
        Logf("   (decision arrived before any controller table; built one "
             "on demand from battle=%p -- %s)",
             reinterpret_cast<void*>(b), ok ? "ok" : "FAILED");
    }
    const ActorSlot* src = (g_controllers.count() > 0) ? g_controllers.ByActor(actor) : nullptr;
    if (!src && g_rtti && b) {
        // Present but stale -- an actor can join mid-battle. Rebuild once more.
        g_controllers.Build(b, *g_rtti);
        src = g_controllers.ByActor(actor);
    }
    char src_name[48] = {};
    if (!src) ActorName(actor, src_name, sizeof(src_name));

    char names[256] = {};
    int w = 0;
    size_t n = 0;
    uint32_t guids[kMaxTargets] = {};
    size_t gn = 0;
    if (targets) {
        uintptr_t begin = 0, end = 0;
        if (SafeRead(reinterpret_cast<uintptr_t>(targets), &begin) &&
            SafeRead(reinterpret_cast<uintptr_t>(targets) + 8, &end) &&
            end >= begin) {
            n = (end - begin) / sizeof(uintptr_t);       // vector<Actor*>: 8-byte elements
            for (size_t k = 0; k < n && k < 6; ++k) {
                uintptr_t t = 0;
                if (!SafeRead(begin + k * sizeof(uintptr_t), &t) || !t) break;
                const ActorSlot* ts = (g_controllers.count() > 0)
                    ? g_controllers.ByActor(t) : nullptr;
                // Fall back to reading the actor directly, so an actor missing
                // from the table still reports a usable name and guid rather
                // than a silent "unknown".
                char tn[48] = {};
                unsigned tg = 0;
                if (!ts) { ActorName(t, tn, sizeof(tn)); tg = ActorGuid(t); }
                const unsigned g = ts ? ts->guid : tg;
                if (gn < kMaxTargets) guids[gn++] = g;

                // Read the rank straight off the actor for anything the table
                // does not hold.
                //
                // CORPSES are the case that matters: they are targetable, they
                // carry the dead actor's guid, and they are NOT in the battle
                // actor array -- a table logged right after one was attacked had
                // six entries and no corpse. So guid -> actor cannot be resolved
                // for a corpse on the receiving machine, and a hero decision
                // targeting one would arrive unusable. A corpse still OCCUPIES a
                // rank, so the rank is the currency that survives.
                unsigned rm = 0;
                if (!ts) {
                    SafeRead(t + off::kActor_RankMask, &rm);
                    // An unresolvable target is the corpse case. Find where it
                    // is kept, once, so it can be resolved rather than skipped.
                    ProbeCorpseLocation(battle, t);
                }
                // Corpses never reach the controller table, so this is the only
                // place their guid is ever observed. Feed it to the watch too,
                // or the exact collision being looked for -- a summon taking a
                // corpse's guid -- would be invisible.
                NoteGuid(g, t, ts ? ts->name : tn);
                char rankbuf[24] = {};
                if (!ts) snprintf(rankbuf, sizeof(rankbuf), " rankMask=0x%X", rm);

                w = AppendF(names, sizeof(names), w,
                              "%s%s(guid=%u%s)%s", k ? ", " : "",
                              ts ? (ts->name[0] ? ts->name : "?") : (tn[0] ? tn : "unknown"),
                              g, ts ? "" : rankbuf, ts ? "" : "*");
            }
        }
    }

    // Hand the resolved guids to the action layer, so a staged decision carries
    // its real targets rather than only the single rank the monster seam uses.

    // HOST -> GUEST, hero decisions.
    //
    // The mirror of the monster direction. A player using the UI takes the
    // dispatcher's parked-skill branch, so FUN_14059dfc0 is never called on the
    // host and there is nothing to intercept earlier -- this execution seam is
    // where the choice first becomes fully known (skill AND targets together).
    //
    // Only heroes: monsters already travel guest -> host, and echoing them back
    // would have each side telling the other what it just said.
    if (src && src->controller == Controller::Local && got_id) {
        ActionKind k = ActionKind::Attack;
        if (strcmp(kind, "FRIENDLY") == 0) k = ActionKind::Friendly;
        else if (strcmp(kind, "TELEPORT") == 0) k = ActionKind::Teleport;

        // A rank for the first target, for the one case a guid cannot cover: a
        // corpse is targetable but is not in the actor array, so it can never be
        // resolved by guid on the far side.
        uint8_t rank = kNoTarget;
        if (gn > 0) {
            const ActorSlot* t0 = g_controllers.ByGuid(guids[0]);
            unsigned rm = t0 ? t0->rank_mask : 0;
            if (rm) {
                for (int b = 0; b < 8; ++b) {
                    if (rm & (1u << b)) { rank = static_cast<uint8_t>(b); break; }
                }
            }
        }
        SendDecision(src->guid, skill_id, k, guids, static_cast<int>(gn), rank,
                     static_cast<uint32_t>(g_doattack_calls), 0, src->actor);
    }

    Logf("DECISION #%lu [%s] rng=%d  %s (%s) uses skill id=%s%d  on %zu target(s): %s",
         g_doattack_calls, kind, BattleStreamState(),
         src ? (src->name[0] ? src->name : "?") : (src_name[0] ? src_name : "not in table"),
         src ? (src->is_hero ? "HERO" : "monster") : "?",
         got_id ? "" : "unreadable:", skill_id, n, n ? names : "(none)");
}

// Replace the engine's chosen targets with the ones the other machine picked.
//
// Rewrites the vector's elements IN PLACE, the same way the monster target
// override rewrites the selector's returned vector: same buffer, existing
// capacity, no reallocation, so the engine's own bookkeeping stays intact. The
// count is only ever shrunk, never grown past capacity.
//
// Guids resolve through the controller table. One that does not resolve is left
// alone rather than zeroed -- a corpse cannot be found this way (they are not in
// the actor array), and writing a null into a target vector the engine is about
// to dereference would be far worse than hitting the wrong target.
// Restore the sender's RNG state immediately before the engine executes.
//
// Everything random about an action -- the hit/dodge roll, the damage roll, the
// effect rolls -- happens inside the original call below, in that order. The
// sender captured its state at this same point, so restoring it here makes both
// machines execute from an identical position no matter what either drew while
// deciding.
void ApplyRngCorrection(const char* who) {
    int32_t rules = 0;
    const int32_t rs = TakeRngCorrection(&rules);
    if (rules) {
        const int was = RulesStreamState();
        if (SetRulesStreamState(rules)) {
            if (was != rules) Logf("   resolve dice realigned for %s: %d -> %d", who, was, rules);
        } else {
            Logf("   resolve dice realignment FAILED for %s (wanted %d)", who, rules);
        }
    }
    if (!rs) return;
    const int before = BattleStreamState();
    if (SetBattleStreamState(rs)) {
        if (before != rs) Logf("   RNG realigned for %s: %d -> %d", who, before, rs);
    } else {
        Logf("   RNG realignment FAILED for %s (wanted %d)", who, rs);
    }
}

// Resolve a guid to an actor, INCLUDING corpses.
//
// The controller table is built from the initiative array, which holds only the
// living -- so a corpse target always failed to resolve and the receiving
// machine silently kept its own. The monster party vector at Battle+0x38 keeps
// the dead as well, so it is the list to fall back to.
uintptr_t ResolveActorByGuid(uintptr_t battle, unsigned guid) {
    if (!guid) return 0;
    const ActorSlot* live = g_controllers.ByGuid(guid);
    if (live && live->actor) return live->actor;
    if (!battle) return 0;

    uintptr_t begin = 0, end = 0;
    if (!SafeRead(battle + off::kBattle_MonsterPartyBegin, &begin)) return 0;
    if (!SafeRead(battle + off::kBattle_MonsterPartyEnd, &end)) return 0;
    if (!begin || end <= begin || (end - begin) > 0x400) return 0;

    for (uintptr_t p = begin; p < end; p += 8) {
        uintptr_t a = 0;
        if (!SafeRead(p, &a) || !a) continue;
        if (ActorGuid(a) == guid) return a;
    }
    return 0;
}

// A TARGET LIST OF OUR OWN, FOR WHEN THE HOST'S IS LONGER. Skills with .extra_targets_chance
// (Pelagic Shaman, Crone, Prophet, Swinetaur, Crocodilian, the Talon Mother...) add a random extra
// target. When the host's game rolled it and this one did not, the selector's vector here has room
// for one, and the second hero would miss the damage and stress on this side only.
// The engine's own vector is never grown (its allocator is not ours: this DLL links its own CRT).
// The three methods take the list as std::vector<Actor*> const& and only read it, so they are
// handed this one instead -- the same three pointers (first, last, end of storage) -- and the
// engine's list is left as the engine made it. Static: it outlives the call until the next
// substituted action, which only starts once this one has resolved.
struct ActorVec { uintptr_t first, last, end; };
ActorVec g_long_targets = {};
uintptr_t g_long_buf[kMaxTargets] = {};

// Returns the list the original should be given: `targets`, or ours.
uintptr_t* ApplyRemoteTargets(uintptr_t battle, uintptr_t* targets, const char* who) {
    if (!targets) return targets;
    uint32_t guids[kMaxTargets] = {};
    const int want = TakeRemoteTargetGuids(guids, kMaxTargets);
    if (want <= 0) return targets;

    uintptr_t begin = 0, end = 0, cap = 0;
    if (!SafeRead(reinterpret_cast<uintptr_t>(targets), &begin) ||
        !SafeRead(reinterpret_cast<uintptr_t>(targets) + 8, &end) ||
        !SafeRead(reinterpret_cast<uintptr_t>(targets) + 16, &cap) || !begin) {
        return targets;
    }
    int room = static_cast<int>((cap - begin) / sizeof(uintptr_t));

    // DEVELOPER TEST ONLY ([diag] test_short_target_list=1): act as if this
    // game's own selector had picked ONE target every time, so every
    // multi-target action from another player takes the path a missed random
    // extra target takes (a Pelagic Shaman's 25% roll is too rare to test on).
    static int short_list = -1;
    if (short_list < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        short_list = static_cast<int>(DdcIniInt("diag", "test_short_target_list", 0, ini));
    }
    if (short_list > 0 && room > 1 && want > 1) room = 1;

    if (want > room) {
        // Every target must resolve, or the engine's own list stays in use (a
        // list with a hole would hand the engine a null to dereference).
        int ok = 0;
        for (int i = 0; i < want && i < kMaxTargets; ++i) {
            const uintptr_t a = ResolveActorByGuid(battle, guids[i]);
            if (!a) break;
            g_long_buf[ok++] = a;
        }
        if (ok == want) {
            g_long_targets.first = reinterpret_cast<uintptr_t>(&g_long_buf[0]);
            g_long_targets.last = g_long_targets.first + static_cast<size_t>(ok) * 8;
            g_long_targets.end = g_long_targets.last;
            Logf("   TARGETS from the other machine: %d of %d applied for %s  (the host's "
                 "game hit more targets than this one picked -- a random extra target)",
                 ok, want, who);
            return reinterpret_cast<uintptr_t*>(&g_long_targets);
        }
        Logf("   TARGETS from the other machine: target %d of %d for %s is not in this "
             "fight -- applying what fits", ok + 1, want, who);
    }
    const int n = (want < room) ? want : room;
    if (n <= 0) return targets;

    int written = 0;
    __try {
        for (int i = 0; i < n; ++i) {
            const uintptr_t resolved = ResolveActorByGuid(battle, guids[i]);
            if (!resolved) {
                // THIS is where a corpse attack diverges: the guid cannot be
                // resolved, this machine keeps its own target, and the two
                // battles kill different things. Silent until now.
                Logf("   TARGET UNRESOLVED for %s: guid=%u is not in the actor "
                     "array (a corpse?) -- keeping our own target, which WILL "
                     "diverge", who, guids[i]);
                continue;
            }
            *reinterpret_cast<uintptr_t*>(begin + static_cast<size_t>(i) * 8) = resolved;
            ++written;
        }
        if (written > 0) {
            *reinterpret_cast<uintptr_t*>(reinterpret_cast<uintptr_t>(targets) + 8) =
                begin + static_cast<size_t>(written) * 8;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("   target substitution FAULTED for %s", who);
        return targets;
    }
    Logf("   TARGETS from the other machine: %d of %d applied for %s%s",
         written, want, who, (want > room) ? "  (vector too small for all)" : "");
    return targets;
}

// Compare OUTCOMES once the engine has actually applied them.
//
// Detector only. It logs what differs and counts it; it never writes game state
// and never tries to pull the battles back together. Reconciliation is a much
// larger thing and deliberately not part of this.
//
// Called AFTER the original, not before: HP only reflects a decision once the
// decision has executed. Snapshotting first would compare the state the turn
// started from and would never see the damage it did -- the very thing that goes
// wrong.
void CheckOutcome(uint32_t seq) {
    if (g_controllers.count() <= 0) return;
    if (CurrentRole() == Role::Host) {
        SendSnapshot(g_controllers, seq);
    } else if (CurrentRole() == Role::Guest) {
        CompareSnapshot(g_controllers, seq);
    }
}

// The commanding game's brain cooldowns for this unit (brain_cooldowns.h), written
// before this game plays the same turn. Only for the unit they were sent for.
int g_watch_armed = 0;   // the monster-panel watchdog, armed by a drop or a resume

void ApplyRemoteCooldowns(uintptr_t actor) {
    int32_t keys[kMaxCooldowns] = {}, vals[kMaxCooldowns] = {};
    uint32_t guid = 0;
    const int n = TakeRemoteCooldowns(&guid, keys, vals, kMaxCooldowns);
    if (n <= 0 || !actor) return;
    const ActorSlot* s = g_controllers.ByGuid(guid);
    if (!s || s->actor != actor) return;
    WriteBrainCooldowns(actor, s->name, keys, vals, n);
}

void DoAttackSkillDetour(uintptr_t battle, uintptr_t actor, uintptr_t skill,
                         uintptr_t* targets) {
    // Applies to MONSTER actions too, not just hero ones.
    //
    // The monster path used to apply only target_rank -- a single rank rewritten
    // into element 0 -- on the assumption that a monster always has one target.
    // It does not: a Necromancer AoE hit two heroes on the guest and one on the
    // host, same skill id, because the host's own selector chose the count and
    // that selector runs BEFORE the RNG correction.
    //
    // The guid list was already on the wire; only the applying was missing. This
    // no-ops unless a remote action was actually consumed, so it stays scoped to
    // substituted turns without needing a role check.
    targets = ApplyRemoteTargets(battle, targets, "attack");
    ApplyRemoteCooldowns(actor);
    HeroAiApplyTarget(battle, actor, skill, targets);
    ApplyRngCorrection("attack");
    LogDecision(battle, "ATTACK", actor, skill, targets);
    const uint32_t seq = static_cast<uint32_t>(g_doattack_calls);
    if (g_doattack_original) g_doattack_original(battle, actor, skill, targets);
    g_outcome_seq = seq;
    g_outcome_pending = true;
}

// Resolves an MSVC-unnamed method from the lambdas defined inside it.
//
// RTTI names those lambdas ("...Battle::Actor_DoSkillFriendly...<lambda_3>..."),
// so the function CONSTRUCTING their vtables is the one RTTI named. Each vtable
// is also referenced by its own std::function glue helper, so the enclosing
// method is the function referencing the MOST of the family -- the glue touches
// exactly one apiece, the method touches them all.
//
// This replaced a string-anchor approach that was wrong twice over: no anchor
// inside Actor_DoAttackSkill is unique (a sibling shares every one), and the
// tie-break "the caller is the one that calls the other" was false because the
// real call site lives in a third function that shares no anchor with either.
uintptr_t ResolveByLambdaFamily(const Resolver& res, const RttiIndex& rtti,
                                const char* needle) {
    uintptr_t best = 0;
    int best_hits = 0;
    uintptr_t tally[16] = {};
    int hits[16] = {};
    int ntally = 0;

    for (const ClassInfo* ci : rtti.Search(needle)) {
        for (const VTable& vt : ci->vtables) {
            uintptr_t fns[8] = {};
            const size_t n = res.FunctionsReferencing(
                reinterpret_cast<uintptr_t>(vt.table), fns, 8);
            for (size_t k = 0; k < n; ++k) {
                int slot = -1;
                for (int i = 0; i < ntally; ++i) if (tally[i] == fns[k]) slot = i;
                if (slot < 0) {
                    if (ntally >= 16) continue;
                    slot = ntally++;
                    tally[slot] = fns[k];
                }
                if (++hits[slot] > best_hits) { best_hits = hits[slot]; best = tally[slot]; }
            }
        }
    }
    if (best) {
        Logf("resolve: %s -> rva 0x%llX (referenced %d lambda vtable(s), %d candidate(s))",
             needle, static_cast<unsigned long long>(best - res.module_base()),
             best_hits, ntally);
    } else {
        Logf("resolve: %s -> NOT FOUND", needle);
    }
    return best;
}

// Battle::Actor_DoSkillFriendly(Actor*, ActorCombatSkill const*,
//                               std::vector<Actor*> const&, bool)
//
// The heal/buff/guard counterpart of Actor_DoAttackSkill. A live test made the
// gap obvious: a player healed, and no DECISION line appeared, because attacks
// and friendly skills execute through different functions. Covering only
// attacks would have dropped every heal, buff and guard silently -- the worst
// kind of gap, since the log would have looked healthy.
using DoFriendlyFn = void (*)(uintptr_t battle, uintptr_t actor, uintptr_t skill,
                              uintptr_t* targets, bool flag);
DoFriendlyFn g_friendly_original = nullptr;

void LogDecision(uintptr_t battle, const char* kind, uintptr_t actor, uintptr_t skill,
                 uintptr_t* targets);

void DoFriendlyDetour(uintptr_t battle, uintptr_t actor, uintptr_t skill,
                      uintptr_t* targets, bool flag) {
    targets = ApplyRemoteTargets(battle, targets, "friendly");
    ApplyRemoteCooldowns(actor);
    HeroAiApplyTarget(battle, actor, skill, targets);
    ApplyRngCorrection("friendly");
    LogDecision(battle, "FRIENDLY", actor, skill, targets);
    const uint32_t seq = static_cast<uint32_t>(g_doattack_calls);
    if (g_friendly_original) g_friendly_original(battle, actor, skill, targets, flag);
    g_outcome_seq = seq;
    g_outcome_pending = true;
}

// Battle::Actor_DoTeleportSkill(Actor*, ActorCombatSkill const*,
//                               std::vector<Actor*> const&)
// Same shape as the attack and friendly methods.
DoAttackSkillFn g_teleport_original = nullptr;

void DoTeleportDetour(uintptr_t battle, uintptr_t actor, uintptr_t skill,
                      uintptr_t* targets) {
    // The attack and friendly paths both do this; teleport was left out, so a
    // skill that MOVES a target resolved to whatever each machine picked for
    // itself. Same omission as the move skill, and the same consequence: ranks
    // diverge, and everything positional after that is wrong.
    targets = ApplyRemoteTargets(battle, targets, "teleport");
    ApplyRemoteCooldowns(actor);
    ApplyRngCorrection("teleport");
    LogDecision(battle, "TELEPORT", actor, skill, targets);
    if (g_teleport_original) g_teleport_original(battle, actor, skill, targets);
}

// Battle::Actor_MoveSkill(Actor*, int)
//
// The odd one out: no skill pointer and no target vector, just an actor and a
// signed rank shift. So it cannot go through LogDecision, and -- more to the
// point -- it will not fit ActionMsg either. A move is a decision a player makes
// and the other machine must reproduce, but "skill id + target rank" cannot
// express it.
//
// It also fires for movement the player did NOT choose: knockbacks and pulls
// from an enemy attack come through here too. Whether those need to cross the
// wire at all depends on whether they are already implied by the attack that
// caused them -- observe first.
using MoveSkillFn = void (*)(uintptr_t battle, uintptr_t actor, int amount);
MoveSkillFn g_move_original = nullptr;
unsigned long g_move_calls = 0;

// The turn whose move was already sent as its decision: one move is sent once.
uintptr_t g_move_sent_actor = 0;
unsigned long g_move_sent_clock = ~0ul;
unsigned long g_moves_refused = 0;

void ApplyRngCorrection(const char* who);

// Makes a move and sees what became of it. AN AFFLICTED HERO MAY REFUSE TO MAKE ROOM
// (Actor::RollActOutReactionData, on the fight's dice): nobody moves and the engine starts the
// same turn again, at the same action count. The next choice is then a decision of its own.
void RunMove(uintptr_t battle, uintptr_t actor, int dest) {
    if (!g_move_original) return;
    g_move_original(battle, actor, dest);
    int state = -1;
    if (g_state_turn_start < 0 || !SafeRead(battle + off::kBattle_State, &state) ||
        state != g_state_turn_start) {
        return;
    }
    ++g_moves_refused;
    g_move_sent_actor = 0;
    ForgetTakenDecision();
    Logf("   the move was refused -- the same turn starts again");
}

bool g_applying_hallway = false;
HallwayMoveMsg g_hallway_queue[8] = {};
int g_hallway_queued = 0;
DWORD g_last_hallway_tick = 0;

uintptr_t g_pass_actor = 0;           // WantPassTurn: this hero passes this turn
unsigned long g_pass_clock = 0;

void MoveSkillDetour(uintptr_t battle, uintptr_t actor, int amount) {
    ++g_move_calls;
    const uintptr_t b = battle ? battle : g_last_battle;
    if (g_controllers.count() == 0 && g_rtti && b) g_controllers.Build(b, *g_rtti);
    const ActorSlot* src = (g_controllers.count() > 0) ? g_controllers.ByActor(actor) : nullptr;
    char nm[48] = {};
    if (!src) ActorName(actor, nm, sizeof(nm));

    // The hero AI's own move, pointed at the rank it chose -- BEFORE anything is
    // sent, so the other machine is told the amount actually used.
    if (src && src->is_hero && src->controller == Controller::Local) {
        amount = HeroAiAdjustMove(actor, amount);
    }

    Logf("MOVE #%lu  %s (%s) to rank index %d", g_move_calls,
         src ? (src->name[0] ? src->name : "?") : (nm[0] ? nm : "?"),
         src ? (src->is_hero ? "HERO" : "monster") : "?", amount);
    if (!BattleIsLive()) {
        NotePartyReordered();
        // A HALLWAY SWAP CROSSES THE WIRE. It used to be caught only afterwards by
        // the party-order check, which reloaded the whole campaign (~15 s).
        if (CurrentRole() == Role::Host && NetPeerConnected() && !g_applying_hallway) {
            HallwayMoveMsg hm{};
            hm.guid = ActorGuid(actor);
            hm.dest = amount;
            if (hm.guid) {
                SendHallwayMove(hm);
                uintptr_t holder = 0;
                SafeRead(g_module_base + off::kGlobal_BattleHolder, &holder);
                Logf("   hallway: host moved hero guid=%u to rank index %d -- telling the guest "
                     "(battle arg %s the raid's battle)", hm.guid, amount,
                     holder && battle == holder + off::kBattleHolder_Battle ? "is" : "is NOT");
            }
        }
    }

    // MOVES MUST CROSS THE WIRE. This used to only observe.
    //
    // Rank is the one piece of state every positional decision depends on, and a
    // move is the only thing that changes it -- so the first unsynced move put
    // the two parties in different orders, and from then on both players were
    // choosing between different arrangements of the same heroes. That is why
    // "moving up" desynced, and why targeting went wrong AFTERWARDS rather than
    // from the start: the attack path already resolves targets by guid, and guid
    // resolution is only as good as the two sides agreeing on who is where.
    //
    // The owner sends; the other side substitutes the amount it is told. Keyed
    // by guid, because rank is precisely what is in dispute.
    int use = amount;
    if (src && src->guid) {
        const bool mine = (src->controller == Controller::Local);
        if (mine && NetPeerConnected()) {
            SendRankMove(src->guid, amount);
            // THE MOVER'S OWN TURN -- a move or a pass, not a knockback. The other
            // side's copy of this turn is parked in skill selection waiting for a
            // SKILL, and a rank shift alone never gives it one: the guest sat on
            // the host's pass until nothing could move. Actor_DoSkill always runs
            // the skill in Actor+0x8E0 (UpdateBattleState case 0x20), so that is
            // the move skill -- send it as this turn's decision.
            const ActorSlot* acting = g_controllers.Current(b);
            if (acting && acting->actor == actor &&
                !(g_move_sent_actor == actor && g_move_sent_clock == g_doattack_calls)) {
                uintptr_t skill = 0;
                int32_t id = 0;
                if (SafeRead(actor + off::kActor_ParkedSkill, &skill) && skill &&
                    SafeRead(skill + off::kSkill_Id, &id)) {
                    g_move_sent_actor = actor;
                    g_move_sent_clock = g_doattack_calls;
                    SendDecision(src->guid, id, ActionKind::Move, nullptr, 0, kNoTarget,
                                 static_cast<uint32_t>(g_doattack_calls + 1),
                                 static_cast<int8_t>(amount));
                    Logf("   MOVE is %s's own turn -- sent as the turn's decision (move "
                         "skill id=%d, shift %d)", src->name[0] ? src->name : "?", id, amount);
                } else {
                    // A PASS has no skill in the slot. Still this turn's decision:
                    // skill id 0, the destination (its own rank) carried as the move.
                    g_move_sent_actor = actor;
                    g_move_sent_clock = g_doattack_calls;
                    SendDecision(src->guid, 0, ActionKind::Move, nullptr, 0, kNoTarget,
                                 static_cast<uint32_t>(g_doattack_calls + 1),
                                 static_cast<int8_t>(amount));
                    Logf("   MOVE is %s's own turn with no skill in its slot (a pass) -- "
                         "sent as the turn's decision", src->name[0] ? src->name : "?");
                }
            }
        } else if (!mine) {
            // A consumed remote move armed a dice correction for an execution seam
            // a move never reaches; left armed, it would be applied to the next
            // attack this side makes on its own.
            (void)TakeRngCorrection();
            int remote = 0;
            if (TakeRemoteRankMove(src->guid, &remote)) {
                if (remote != amount) {
                    Logf("   MOVE corrected: the other machine shifted %s by %d, "
                         "not %d -- applying theirs so the two parties stay in "
                         "the same order",
                         src->name[0] ? src->name : "?", remote, amount);
                }
                use = remote;
            } else {
                // Knockbacks arrive as a consequence of an attack that is already
                // synced, so an unmatched move is usually fine. Saying so once
                // keeps a real gap from hiding among them.
                static bool said = false;
                if (!said) {
                    said = true;
                    LogV("   MOVE unmatched for %s (shift %d) -- no rank move from "
                         "the other machine. Expected for knockbacks, which follow "
                         "an attack that is already synchronised",
                         src->name[0] ? src->name : "?", amount);
                }
            }
        }
    }

    unsigned mask_before = 0, mask_after = 0;
    SafeRead(actor + off::kActor_RankMask, &mask_before);
    RunMove(battle, actor, use);
    SafeRead(actor + off::kActor_RankMask, &mask_after);
    HeroAiLearnMove(use, mask_before, mask_after);
}

// Find one of a HERO's skills by id, reading the two-level array directly.
//
// The first attempt called the engine's own lookup,
// actor->vtbl[0x60/8](actor, 1, id, 0), on the assumption that its argument was
// a skill id. It is not: that argument is an INDEX into a list the engine builds
// on the spot, so passing a hash was always out of range and the call returned
// null every time -- four resolves, four nulls, no fault to show for it.
//
// Decompiling it gave up the real structure instead, which is better than the
// call anyway: pure reads, no engine entry, no arguments to get wrong.
//
//     outer = *(Actor + 0x12B0)
//     slots = [*(outer+0xBD0) .. *(outer+0xBD8))   0x18 per entry
//     inner = slots[i]                              nested vector, one per LEVEL
//     skill = inner_begin + level * 0x508
uintptr_t FindHeroSkillById(uintptr_t actor, int32_t skill_id) {
    uintptr_t outer = 0;
    if (!SafeRead(actor + off::kActor_HeroSkillOuter, &outer) || !outer) return 0;

    uintptr_t begin = 0, end = 0;
    if (!SafeRead(outer + off::kHeroOuter_SlotsBegin, &begin)) return 0;
    if (!SafeRead(outer + off::kHeroOuter_SlotsEnd, &end)) return 0;
    if (!begin || end <= begin) return 0;

    // THE HERO'S OWN LEVEL, not the first record with the id. Every level of a skill
    // carries the same id, so the old scan always returned LEVEL 0: the guest fought
    // with un-upgraded skills (5% accuracy per level, damage and effects too). Found
    // 2026-09-13 when a fight parted on hit rolls -- host 0.90 vs guest 0.85 on the
    // same roll -- for exactly the heroes whose used skill was level 1 (Plague
    // Grenade, Duelist's Advance, Smite), while the Vestal's level-0 Judgement and
    // every monster skill matched. The engine's skill list (FUN_1405c86c0) reads the
    // level of slot s as *(*(Hero+0x1370) + s*4).
    uintptr_t level_of_slot = 0;
    SafeRead(actor + off::kHero_SkillLevels, &level_of_slot);
    const size_t slots = (end - begin) / off::kHeroSlotStride;
    for (size_t i = 0; i < slots && i < 32; ++i) {
        uintptr_t ib = 0, ie = 0;
        if (!SafeRead(begin + i * off::kHeroSlotStride, &ib)) continue;
        if (!SafeRead(begin + i * off::kHeroSlotStride + 8, &ie)) continue;
        if (!ib || ie <= ib) continue;

        int32_t sid = 0;
        if (!SafeRead(ib + off::kSkill_Id, &sid) || sid != skill_id) continue;
        const size_t levels = (ie - ib) / off::kHeroSkillStride;
        int level = 0;
        if (level_of_slot) SafeRead(level_of_slot + i * 4, &level);
        if (level < 0 || static_cast<size_t>(level) >= levels) level = 0;
        return ib + static_cast<size_t>(level) * off::kHeroSkillStride;
    }
    // NOT IN THE CLASS SKILLS: a hero's MOVE is a combat skill of its own (the
    // host's AI moves Renold with skill id 16545747, executed as FRIENDLY on the
    // ally whose place he takes). Unresolved, the guest fell back to its own
    // autobattle for that turn and the two fights parted. The engine's combat
    // list holds it.
    return FindCombatSkillById(actor, skill_id);
}

// A MOVE THAT REACHES THE ENGINE'S OWN PICKER. A hero the engine will not let wait (an
// afflicted hero acting on its own, or an owner that was not in the fight yet) is asked for
// here, and what goes back is a skill. Played as a skill, a move counts as an action and rolls
// dice; the game that made it did neither (Actor_MoveSkill), so the fights parted. The move
// skill is handed back only to bring the engine to target selection, where the move is made.
struct AutoMove {
    uintptr_t actor = 0;
    unsigned long clock = 0;
    unsigned long gen = 0;
    int dest = 0;
};
AutoMove g_auto_move;

uintptr_t TakeMoveForPicker(uintptr_t actor, unsigned guid, const ActionMsg& pending) {
    const uintptr_t skill = FindHeroSkillById(actor, off::kSkillId_Move);
    int32_t taken = 0;
    int junk = 0;
    if (!skill || !g_move_original || !TakeRemoteSkill(guid, &taken)) return 0;
    ApplyRngCorrection("move");             // an ally in the way may refuse, by the dice
    TakeRemoteRankMove(guid, &junk);        // its rank move is redundant now
    g_auto_move = {actor, g_doattack_calls, g_battle_gen, pending.move_ranks};
    Logf("HERO SEAM: guid=%u moves to rank %d as its player chose -- made once the game is "
         "choosing targets", guid, pending.move_ranks + 1);
    return skill;
}

void MakeAutoMove(uintptr_t battle, const ActorSlot* cur) {
    if (!g_auto_move.actor) return;
    const AutoMove m = g_auto_move;
    g_auto_move = AutoMove{};
    if (!cur || cur->actor != m.actor || m.clock != g_doattack_calls || m.gen != g_battle_gen) {
        return;
    }
    NoteTurnAnswered(cur->actor, g_doattack_calls);
    Logf("turn: %s moves to rank %d, as the other machine did", cur->name[0] ? cur->name : "?",
         m.dest + 1);
    __try {
        RunMove(battle, cur->actor, m.dest);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("turn: driving %s's move raised an exception", cur->name);
    }
}

uintptr_t AutoSelectDetour(uintptr_t battle, char flag) {
    ++g_auto_calls;

    unsigned index = 0;
    uintptr_t actors = 0, actor = 0;
    SafeRead(battle + off::kBattle_CurrentActorIndex, &index);
    SafeRead(battle + off::kBattle_ActorArray, &actors);
    if (actors) SafeRead(actors + index * off::kBattleActorEntryStride, &actor);

    HoldTurnWhileLoading();

    // GUEST side of the hero path -- observing only.
    //
    // If the host has already told us what this hero does, resolve its skill by
    // id and report what we WOULD substitute next to what our own AI picked. A
    // match means the id survived the wire and the engine's own lookup agrees;
    // only then is it worth actually returning it.
    const unsigned aguid = actor ? ActorGuid(actor) : 0;
    g_selector_guid = aguid;
    g_selector_clock = g_doattack_calls;

    // Wait for the host's decision before this hero acts. Symmetric to the
    // host's gate on monster turns: the actor is owned by the other player, so
    // this side must not decide for it.
    if (g_gate_ms > 0 && aguid) {
        const ActorSlot* slot = (g_controllers.count() > 0)
            ? g_controllers.ByActor(actor) : nullptr;
        if (slot && slot->controller == Controller::Remote && SeatMayAnswer(*slot)) {
            SetExpectedSeq(static_cast<uint32_t>(g_doattack_calls + 1));
            WaitForRemoteAction(aguid);
        }
    }

    // Decide BEFORE running the local AI, never after.
    //
    // The AI ran first and its answer was then discarded -- which looked
    // harmless and was not. Selecting a skill CONSUMES RANDOM DRAWS, and the
    // host runs no hero AI at all because a player is choosing. So every
    // discarded decision advanced the guest's RNG stream one step further than
    // the host's, and the next roll differed: same hero, same skill, same
    // target, and the attack landed on one machine while the other dodged.
    //
    // Same seed is not the same sequence. Speculative work that touches the RNG
    // has to be skipped, not undone.
    ActionMsg pending{};
    if (aguid && PeekRemoteAction(aguid, &pending)) {
        if (g_hero_substitute && pending.kind == static_cast<uint8_t>(ActionKind::Move)) {
            const uintptr_t move = TakeMoveForPicker(actor, aguid, pending);
            if (move) return move;
        }
        const uintptr_t want = FindHeroSkillById(actor, pending.skill_id);
        int got_id = 0;
        const bool ok = want && SafeRead(want + off::kSkill_Id, &got_id) &&
                        got_id == pending.skill_id;

        if (ok && g_hero_substitute) {
            int32_t taken = 0;
            TakeRemoteSkill(aguid, &taken);      // frees the slot, arms the targets
            Logf("HERO SEAM: guid=%u USING the host's skill id=%d -> %p "
                 "(local AI skipped, so it draws no RNG)",
                 aguid, pending.skill_id, reinterpret_cast<void*>(want));
            return want;
        }

        Logf("HERO SEAM: host wants guid=%u skillId=%d -> resolved %p (id=%d, %s) [%s]",
             aguid, pending.skill_id, reinterpret_cast<void*>(want), got_id,
             ok ? "MATCHES" : "MISMATCH",
             g_hero_substitute ? "NOT substituting -- unresolved" : "observing only");
    }

    // The host's own heroes, played by the developer hero AI instead of the
    // engine's dice. Asked BEFORE the original runs: the original draws RNG, and
    // a discarded draw is exactly the drift described above.
    if (HeroAiEnabled() && actor) {
        if (g_controllers.count() == 0 && g_rtti) g_controllers.Build(battle, *g_rtti);
        const uintptr_t mine = HeroAiChoose(battle, actor);
        if (mine) return mine;
    }

    const uintptr_t chosen = g_auto_original ? g_auto_original(battle, flag) : 0;

    const ActorSlot* cur = (g_controllers.count() > 0) ? g_controllers.ByActor(actor) : nullptr;
    const SkillList skills = actor ? DumpActorSkills(actor) : SkillList{};
    const int idx = (chosen && skills.count && chosen >= skills.begin)
        ? static_cast<int>((chosen - skills.begin) / off::kSkillStride) : -1;

    // index=-1 for every hero: DumpActorSkills walks
    // actor -> GetDefinition -> +0x13F8 class -> +0xBA8 skill array, and that
    // class-pointer walk does not work for heroes (the same walk that made hero
    // NAMES read as "?" until the name read was moved ahead of it).
    //
    // So read the skill's own ID instead. The dispatcher itself resolves a skill
    // from an id via a virtual --
    //     skill = actor->vtbl[0x60/8](actor, 1, battle->skillIdOverride, 0)
    // -- so an id is something the engine can turn back into a skill for EITHER
    // side, without the mod having to locate a hero's skill array at all. That
    // makes it a better wire value than an index, which only means something
    // relative to an array we cannot reliably find.
    int skill_id = 0;
    const bool got_id = chosen && SafeRead(chosen + off::kSkill_Id, &skill_id);

    Logf("HERO SEAM: autoSelect #%lu flag=%d  actor=%p %s (%s)  chose=%p index=%d id=%s%d",
         g_auto_calls, static_cast<int>(flag), reinterpret_cast<void*>(actor),
         cur ? (cur->name[0] ? cur->name : "?") : "not in table",
         cur ? (cur->is_hero ? "HERO" : "monster") : "?",
         reinterpret_cast<void*>(chosen), idx, got_id ? "" : "unreadable:", skill_id);
    return chosen;
}

} // namespace

int TakePlayerTargetRank(bool* ally) {
    const int v = g_player_target_rank;
    if (ally) *ally = v >= 0 && g_player_target_ally;
    g_player_target_rank = -1;
    g_player_target_ally = false;
    return v;
}

TurnInput CurrentTurnInput() {
    const uintptr_t battle = g_last_battle;
    if (!battle) return TurnInput::NotDeciding;
    if (g_state_select_skill < 0 && g_state_select_targets < 0) {
        return TurnInput::NotDeciding;      // states never resolved; stay inert
    }

    // Read the state fresh rather than trusting the frame tick's cache: input
    // is polled before the logic runs, and a stale state would gate the wrong
    // moment by one frame.
    int state = 0;
    if (!SafeRead(battle + off::kBattle_State, &state)) return TurnInput::NotDeciding;
    if (state != g_state_select_skill && state != g_state_select_targets) {
        return TurnInput::NotDeciding;
    }

    if (g_controllers.count() <= 0) return TurnInput::Unknown;
    const ActorSlot* cur = g_controllers.Current(battle);
    if (!cur) return TurnInput::Unknown;

    switch (cur->controller) {
    case Controller::Remote: return TurnInput::Remote;
    case Controller::Local:  return TurnInput::Local;
    default:                 return TurnInput::Unknown;   // AI: not ours to block
    }
}

// Hand a waiting monster turn the skill it is waiting for.
//
// THE HALF THAT WAS MISSING. Claiming player control (player_monster.cpp) takes
// the engine down the branch that does NOT ask the AI:
//
//     controller = actor->vtable[4]();
//     if (controller == 0)  -> GetMonsterAISelectSkill()   // answer now
//     else                  -> skill = actor->parked_0x8E0 // wait for one
//
// and nothing in the mod ever wrote that field. So the first attempt did
// exactly what it was told: the game kept rendering, kept animating, and waited
// forever for a skill nobody was going to park.
//
// The field's format is not a guess. Every do_skill line in the log, monsters
// included, shows Actor+0x8E0 already holding a Skill* whose +0x4C is the id
// the wire carries -- the AI path parks one too. Writing it is doing by hand
// what the engine does with the selector's return value.
//
// BOTH SIDES USE THIS, and that is what removes the last pause. A monster turn
// has exactly one source of truth:
//
//   ours   -> the local player's answer, from the queue monster_control fills
//   theirs -> the other machine's decision, off the wire
//
// Neither blocks. If the answer is not here yet the turn simply stays parked
// and the game carries on running, which is the entire point: the side that is
// waiting keeps rendering instead of freezing with a stale frame.
// The write itself, shared by both. Targets follow the route they always have:
// ours goes to the target selector's seam as a rank, theirs was armed by
// TakeRemoteSkill and is applied at the execution seam. Nothing about targeting
// changes here, so the wire format, the RNG correction and the desync detector
// are untouched.
void WriteParkedSkill(const ActorSlot* cur, uintptr_t skill, int rank, bool ally = false) {
    if (IsBadWritePtr(reinterpret_cast<void*>(cur->actor + off::kActor_ParkedSkill),
                      sizeof(uintptr_t))) {
        Logf("turn: %s parked slot is not writable -- skipped", cur->name);
        return;
    }
    __try {
        *reinterpret_cast<volatile uintptr_t*>(cur->actor + off::kActor_ParkedSkill) = skill;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("turn: writing %s parked skill faulted -- skipped", cur->name);
        return;
    }

    // EVERY parked turn sets the forced target, including to "none". Only ever
    // setting it left a player's rank behind for the next turn to consume: the
    // Carrion Eater's panel target (rank 1) was applied to the Swine Chopper's
    // game-chosen Ball and Chain, which cannot reach rank 1, and it hit Renold
    // there anyway -- on both machines, so nothing flagged it.
    g_player_target_rank = rank >= 0 ? rank : -1;
    g_player_target_ally = rank >= 0 && ally;
    NoteTurnAnswered(cur->actor, g_doattack_calls);

    int32_t id = 0;
    SafeRead(skill + off::kSkill_Id, &id);
    Logf("turn: parked %s skill (id=%d, %p) for %s [%s]%s -- the game never stopped",
         rank >= 0 ? "our own" : "the other machine's",
         id, reinterpret_cast<void*>(skill), cur->name,
         cur->is_hero ? "hero" : "monster",
         rank >= 0 ? "" : " (targets come with it)");
}

void ParkTurnSkill(const ActorSlot* cur) {
    if (!PlayerControlledMonstersActive()) return;
    if (!cur || !cur->actor) return;
    // The game is standing still for a player who is loading: a turn that waits
    // for an answer keeps waiting, whether the answer is here or not.
    if (BarrierHolding()) return;
    if (cur->controller == Controller::AI) return;

    // Heroes only when they are the OTHER player's. A hero this side commands
    // is being played through the game's own UI and must not be answered for.
    if (cur->is_hero && (cur->controller != Controller::Remote || !g_hero_substitute)) {
        return;
    }

    uintptr_t already = 0;
    if (!SafeRead(cur->actor + off::kActor_ParkedSkill, &already)) return;

    // Report what the field holds when a claimed turn opens, once per turn. If
    // it is ever non-zero here the engine is NOT clearing it between turns,
    // which would mean a monster silently repeating last turn's skill -- worth
    // knowing from a log line rather than from a confusing fight.
    static unsigned reported_guid = 0;
    if (reported_guid != cur->guid) {
        reported_guid = cur->guid;
        Logf("monster turn: %s parked[0x8E0]=%p on entry (%s)",
             cur->name[0] ? cur->name : "monster", reinterpret_cast<void*>(already),
             already ? "STALE -- engine did not clear it" : "clear, ours to fill");
    }
    // A non-zero value here is NOT someone else's live choice -- the engine does
    // not clear this field between turns, so it is last turn's skill. Bailing
    // out on it was the bug: the engine then read the stale skill and fired
    // immediately, replaying an old decision against locally chosen targets
    // instead of waiting for the wire. The detour clears it at the start of
    // each claimed turn; if it is still set here the clear has not run yet, so
    // wait rather than trust it.
    if (already && !TurnCleared(cur->actor)) return;

    // A MOVE OR A PASS IS NOT REPRODUCED BY A SKILL POINTER.
    //
    // The sender reads the move skill out of the slot the engine had already
    // filled, and that object is in neither the hero's skill lists nor anywhere
    // reachable on the actor -- a guest sent one sat parked ("did not resolve")
    // until the stall alarm fired. But a move needs nothing more than "this
    // actor shifts N ranks", which the decision now carries, so the engine's own
    // Actor_MoveSkill is driven directly instead.
    if (cur->controller == Controller::Remote) {
        ActionMsg pending{};
        if (PeekRemoteAction(cur->guid, &pending) &&
            pending.kind == static_cast<uint8_t>(ActionKind::Move)) {
            SetExpectedSeq(static_cast<uint32_t>(g_doattack_calls + 1));
            int32_t taken_id = 0;
            if (!TakeRemoteSkill(cur->guid, &taken_id)) return;   // not this turn yet
            ApplyRngCorrection("move");     // an ally in the way may refuse, by the dice
            int junk = 0;
            TakeRemoteRankMove(cur->guid, &junk);   // its rank move is redundant now
            const int shift = pending.move_ranks;
            const uintptr_t battle = CurrentBattle();
            if (!battle || !g_move_original) {
                Logf("turn: %s was sent a move of %d rank(s) but the engine's move is "
                     "not hooked -- leaving the turn parked", cur->name, shift);
                return;
            }
            Logf("turn: %s moves %d rank(s), as the other machine did -- driving the "
                 "engine's own move", cur->name[0] ? cur->name : "?", shift);
            NoteTurnAnswered(cur->actor, g_doattack_calls);
            __try {
                RunMove(battle, cur->actor, shift);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                Logf("turn: driving %s's move raised an exception", cur->name);
            }
            return;
        }
    }

    uintptr_t skill = 0;
    int rank = -1;
    bool ally_pick = false;        // the panel's pick is on this creature's own side

    // Hero skills live in a different structure from monster skills -- a
    // two-level walk with its own stride -- so they get their own lookup.
    if (cur->is_hero) {
        SetExpectedSeq(static_cast<uint32_t>(g_doattack_calls + 1));
        int32_t remote_id = 0;
        if (!TakeRemoteSkill(cur->guid, &remote_id)) return;   // not here yet
        skill = FindHeroSkillById(cur->actor, remote_id);
        int32_t got = 0;
        if (!skill || !SafeRead(skill + off::kSkill_Id, &got) || got != remote_id) {
            Logf("hero turn: %s was sent skillId=%d but it did not resolve -- "
                 "leaving the turn parked rather than substituting a wrong skill",
                 cur->name, remote_id);
            return;
        }
        WriteParkedSkill(cur, skill, -1);
        return;
    }

    const SkillList sl = SkillListOf(cur->actor);
    if (!sl.begin || sl.count <= 0) return;

    if (cur->controller == Controller::Local) {
        int pick = -1;
        if (!TakeQueuedDecision(cur->guid, &pick, &rank, &ally_pick)) return;   // still thinking
        g_answered_guid = cur->guid;                // this turn is answered; don't ask again
        // NOTHING THE PLAYER HAS IS USABLE (every skill out of rank or out of
        // reach), so the panel handed this turn to the game. Ask the engine's own
        // monster brain -- the trampoline, not our detour -- for the skill it
        // would have used; the engine then picks the targets itself, exactly as
        // for any creature it plays.
        // PASS: the engine's own pass is a move to the rank the actor already
        // holds (Actor_MoveSkill: destination == current rank -> "pass"). Through
        // the move detour, so the host is told exactly as for a move.
        if (pick == kPassTurn) {
            const uintptr_t battle = CurrentBattle();
            unsigned rm = 0;
            SafeRead(cur->actor + off::kActor_RankMask, &rm);
            int here = -1;
            for (int b = 0; b < 8 && here < 0; ++b) if (rm & (1u << b)) here = b;
            if (!battle || here < 0) return;
            NoteTurnAnswered(cur->actor, g_doattack_calls);
            Logf("monster turn: %s passes, as the player chose", cur->name[0] ? cur->name : "?");
            MoveSkillDetour(battle, cur->actor, here);
            return;
        }
        if (pick == kLetGameChoose) {
            // The first skill the ENGINE says can be used now, with the engine
            // choosing its targets. Not the monster brain: calling the brain from
            // here, outside the selector it belongs to, preceded a guest dying in
            // target selection with no exception to catch.
            const uintptr_t battle = CurrentBattle();
            uintptr_t chosen = 0;
            for (int i = 0; battle && i < sl.count && !chosen; ++i) {
                const uintptr_t cand = sl.begin + static_cast<size_t>(i) * off::kSkillStride;
                if (EngineSkillUsable(battle, cur->actor, cand)) chosen = cand;
            }
            if (!chosen) {
                static uintptr_t said_actor = 0;
                static unsigned long said_clock = ~0ul;
                if (said_actor != cur->actor || said_clock != g_doattack_calls) {
                    said_actor = cur->actor;
                    said_clock = g_doattack_calls;
                    Logf("monster turn: the game has nothing for %s to do either -- the turn "
                         "stays open", cur->name[0] ? cur->name : "?");
                }
                return;
            }
            Logf("monster turn: %s -- the game chose, because nothing the player had "
                 "could be used", cur->name[0] ? cur->name : "?");
            WriteParkedSkill(cur, chosen, -1);
            return;
        }
        if (pick < 0 || pick >= sl.count) {
            Logf("monster turn: %s answered skill %d but it has %d -- ignored",
                 cur->name, pick + 1, sl.count);
            return;
        }
        skill = sl.begin + static_cast<size_t>(pick) * off::kSkillStride;
    } else {
        // The other player's decision. Same ordering the blocking path used:
        // arm the expected sequence, then consume -- TakeRemoteSkill also arms
        // the targets that the execution seam applies a moment later.
        SetExpectedSeq(static_cast<uint32_t>(g_doattack_calls + 1));
        int32_t remote_id = 0;
        if (!TakeRemoteSkill(cur->guid, &remote_id)) return;   // not here yet

        // By ID, never by position: an index only means something relative to an
        // array both machines must agree on, and an id is the skill's own
        // identity.
        for (int i = 0; i < sl.count; ++i) {
            const uintptr_t cand = sl.begin + static_cast<size_t>(i) * off::kSkillStride;
            int32_t id = 0;
            if (SafeRead(cand + off::kSkill_Id, &id) && id == remote_id) {
                skill = cand;
                break;
            }
        }
        if (!skill) {
            Logf("monster turn: %s was sent skillId=%d but has no such skill -- "
                 "leaving the turn parked rather than substituting a wrong one",
                 cur->name, remote_id);
            return;
        }
    }

    WriteParkedSkill(cur, skill, rank, ally_pick);
}

// The live Battle, read from the engine's own global rather than inferred from a
// hook. See kGlobal_BattleHolder: the dispatcher gets it this way too.
uintptr_t CurrentBattle();

int CurrentBattleStateForLog() {
    const uintptr_t b = CurrentBattle();
    if (!b) return -1;
    int state = 0;
    if (!SafeRead(b + off::kBattle_State, &state)) return -1;
    return state;
}

bool PassTurnHereOnly(unsigned guid) {
    const uintptr_t battle = CurrentBattle();
    if (!battle || !g_move_original || g_controllers.count() <= 0) return false;
    int state = 0;
    if (!SafeRead(battle + off::kBattle_State, &state)) return false;
    if (state != g_state_select_skill && state != g_state_select_targets) return false;
    const ActorSlot* cur = g_controllers.Current(battle);
    if (!cur || cur->guid != guid || !cur->is_hero) return false;
    unsigned rm = 0;
    SafeRead(cur->actor + off::kActor_RankMask, &rm);
    int here = -1;
    for (int b = 0; b < 8 && here < 0; ++b) if (rm & (1u << b)) here = b;
    if (here < 0) return false;
    NoteTurnAnswered(cur->actor, g_doattack_calls);
    g_move_original(battle, cur->actor, here);       // the trampoline: nothing is sent
    return true;
}

void WantPassTurn(uintptr_t actor) {
    if (g_pass_actor == actor && g_pass_clock == DecisionClock()) return;
    g_pass_actor = actor;
    g_pass_clock = DecisionClock();
}

uintptr_t CurrentBattle() {
    if (!g_module_base) return g_last_battle;
    uintptr_t holder = 0;
    if (!SafeRead(g_module_base + off::kGlobal_BattleHolder, &holder) || !holder) {
        return g_last_battle;
    }
    const uintptr_t b = holder + off::kBattleHolder_Battle;

    // Cross-check once against the pointer the monster hook produces, so a wrong
    // offset shows up as a mismatch in the log rather than as silent nonsense.
    static bool checked = false;
    if (!checked && g_last_battle) {
        checked = true;
        Logf("battle global: %p (hook said %p) -- %s", reinterpret_cast<void*>(b),
             reinterpret_cast<void*>(g_last_battle),
             b == g_last_battle ? "MATCH" : "MISMATCH, the global is wrong");
    }
    return b;
}

void WatchForStall(int state, const ActorSlot* cur);   // defined below
void CheckPlayersInFight();                              // defined below

// THE GUEST NUMBERS A FIGHT'S ACTIONS THE WAY THE HOST DOES.
//
// The clock never resets between battles, so it only agrees across a boundary
// if both games executed exactly the same number of actions in every earlier
// fight -- and a guest that joined the campaign late, or reloaded it, has not.
// Snapshots are compared by clock value, so a guest one fight behind compares
// every turn against a different turn, and "corrects" health it should not.
//
// Taken once per battle, before this side has executed anything in it: the
// battle's starting count normally, or the host's current count when the guest
// has just loaded a fight the host is already part way through (the host holds
// that fight still while the guest loads, so the count cannot move under it).
void AdoptHostClock() {
    if (g_clock_adopted || CurrentRole() != Role::Guest) return;
    if (g_doattack_calls != g_battle_start_clock) {   // already acting: too late
        g_clock_adopted = true;
        return;
    }
    GameStateMsg peer{};
    if (!PeerGameState(&peer) || !peer.in_battle) return;
    const unsigned long want = g_joining_fight ? peer.decision_clock : peer.battle_start_clock;
    g_clock_adopted = true;
    if (want != g_doattack_calls) {
        Logf("battle: numbering this fight's actions from %lu as the host does (was %lu)%s",
             want, g_doattack_calls,
             g_joining_fight ? " -- joined a fight already in progress" : "");
        g_doattack_calls = want;
        g_battle_start_clock = want;
        SetExpectedSeq(static_cast<uint32_t>(want));
    }
    g_joining_fight = false;
}

void ApplyHallwayMoves() {
    if (g_hallway_queued == 0 || g_battle_live || !g_move_original || !g_module_base) return;
    uintptr_t holder = 0;
    if (!SafeRead(g_module_base + off::kGlobal_BattleHolder, &holder) || !holder) return;
    uintptr_t b = 0, e = 0;
    SafeRead(holder + kHolder_Begin, &b);
    SafeRead(holder + kHolder_End, &e);
    for (int q = 0; q < g_hallway_queued; ++q) {
        const HallwayMoveMsg& m = g_hallway_queue[q];
        uintptr_t hero = 0;
        for (uintptr_t p = b; b && e > b && p < e; p += 8) {
            uintptr_t a = 0;
            if (SafeRead(p, &a) && a && ActorGuid(a) == m.guid) { hero = a; break; }
        }
        if (!hero) {
            Logf("hallway: the host moved hero guid=%u, who is not in this party", m.guid);
            continue;
        }
        bool ok = true;
        g_applying_hallway = true;
        __try {
            g_move_original(holder + off::kBattleHolder_Battle, hero, m.dest);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ok = false;
        }
        g_applying_hallway = false;
        g_last_hallway_tick = GetTickCount();
        Logf("hallway: moved hero guid=%u to rank index %d to match the host%s", m.guid,
             m.dest, ok ? "" : " -- it raised an exception");
    }
    g_hallway_queued = 0;
}

// The engine has no fight any more: everything that belonged to it is forgotten here.
void OnFightOver() {
    // "A fight was live", not "the table has actors": a seats message that
    // arrived between the engine ending the fight and this poll noticing it
    // rebuilt the table from the finished fight -- empty -- and everything
    // below was skipped: the fight's numbering, its monsters' players and its
    // waiting decisions all went into the next fight (2026-10-10, a team
    // change the host makes at the fight's end lands exactly there).
    if (g_battle_live || g_controllers.count() > 0) {
        // Report the numbers a second battle depends on.
        //
        // Actor guids restart with each fight but the shared decision clock
        // does not, so the two sides only stay in step across a battle
        // boundary if they executed the SAME number of actions in the one
        // that just ended. That has never been checked -- everything so far
        // has been a single scripted fight. If these two lines disagree
        // between host and guest, the clock is the first thing to fix.
        HeroAiBattleOver();
        Logf("battle over -- controller table cleared (%d actors), "
             "decision clock now %lu, snapshots checked %lu with %lu "
             "disagreement(s)",
             g_controllers.count(), g_doattack_calls,
             SnapshotsChecked(), SnapshotMismatches());
        g_stats_dumped_this_battle = false;
        g_battle_dumped_this_battle = false;
        // Decisions still waiting belong to the fight that just ended here --
        // a guest reloading mid-fight kept the ones it never reached and met
        // them again, stale, in the fight it came back to.
        ForgetRemoteActions();
        // The last action of a fight never reaches bs_prepare_next_turn.
        if (g_outcome_pending) {
            g_outcome_pending = false;
            CheckOutcome(g_outcome_seq);
        }
        g_controllers.Clear();
        SeatsBattleOver();
        InitiativeSyncBattleOver();
        ResolveSyncBattleOver();
        TurnDiceBattleOver();
        g_answered_guid = 0;
        g_fight_item_used = false;
        // The next fight numbers its monsters afresh, so a mapping from
        // this one would translate into creatures that no longer exist.
        GuidMapClear();
        g_last_state = -1;
        LogPlayerMonsterCounters();
    }
    SetMonsterTurnActive(false);
    RestoreAutobattle();
    g_battle_live = false;
    g_named_this_battle = false;
}

// The first frame of a fight, new or joined.
void OnFightBegins() {
    ++g_battle_gen;
    g_surprise_settled = false;
    g_battle_start_clock = g_doattack_calls;
    g_clock_adopted = false;
    g_save_seen = false;
    LoadMemoryOnFightBegins();
    g_roll_since_save = false;
    g_apply_turn_place = g_joining_fight ? g_join_turn_place : kFightTurnNone;
    g_join_turn_place = kFightTurnNone;
}

// Ask this player about the next monster they command, and drop questions that have become
// pointless (it died, its turn is over, the engine is not choosing).
void OfferMonsterTurns(uintptr_t battle, int state) {
    if (g_controllers.count() > 0) {
    // A monster can die between being asked about and its turn. Drop
    // the question, or the sticky mid-choice rule pins it to a dead
    // creature and no live monster is ever asked about again.
    const unsigned asking = MonsterControlAskingGuid();
    if (asking) {
        const ActorSlot* still = g_controllers.ByGuid(asking);
        // ByGuid answers from the cached table, which can outlive the actor --
        // so being found is not evidence of being alive.
        if (!still || still->is_hero || still->controller != Controller::Local ||
            !ActorStillInBattle(battle, still->actor)) {
            MonsterControlCancelAsking();
            MonsterControlForgetQueued(asking);
        }
    }

    unsigned cur_idx = 0;
    SafeRead(battle + off::kBattle_CurrentActorIndex, &cur_idx);
    // THE ENGINE'S INDEX SPACE, NOT OUR COUNT. cur_idx and
    // ActorSlot::index are positions in the engine's actor array, which keeps a
    // corpse's slot; our table skips the dead. Stepping "% count()" wrapped past
    // the last living actor once anything had died: with 7 of 8 alive, the
    // acting Pelagic Grouper at engine index 7 became 7 % 7 = 0 -- a hero -- so
    // it was never asked about, the watchdog fired once and gave up, and the
    // fight stood still for good. Span the highest engine index instead.
    int n = static_cast<int>(cur_idx) + 1;
    for (int i = 0; i < g_controllers.count(); ++i) {
        const int ix = g_controllers.slots()[i].index;
        if (ix + 1 > n) n = ix + 1;
    }
    // Ask about EVERY monster this side owns, not just the one acting
    // next.
    //
    // Asking one turn ahead only gives the player the gap between two
    // turns to answer in -- often less than a second -- so most turns
    // still arrived unanswered and blocked. Since the queue holds eight
    // decisions, the whole round can be answered up front: four
    // questions during the quiet part of a round, then every monster
    // turn resolves without stopping the game.
    //
    // Scanning still STARTS at the next actor, so the most urgent
    // question is asked first; it simply no longer stops there.
    //
    // UNLESS the engine is waiting for us properly, in which case asking
    // ahead is actively wrong.
    //
    // Answering early was never something anyone wanted -- it existed
    // because a monster turn froze the game, and a queued answer was the
    // only way to avoid the freeze. Now that a claimed turn WAITS while the
    // game runs, the question belongs on the turn it is about: the engine
    // puts its own selector over the monster and highlights what the skill
    // can reach, which is the whole reason to play this way. A queued answer
    // resolves the turn before any of that appears, so a round the player
    // answered ahead looks exactly like the AI taking over.
    //
    // So with player control active, only the acting monster is asked about,
    // starting at step 0 instead of 1. The look-ahead stays for the blocking
    // path, which still needs it.
    const bool waits_for_us = PlayerControlledMonstersActive();
    // ONLY WHILE THE ENGINE IS ACTUALLY CHOOSING.
    //
    // Battle+CurrentActorIndex moves on as soon as a turn ends, well before the engine starts the
    // next one -- attack animations, death checks, DOT ticks and the round's initiative roll all
    // run with the index already pointing at someone. Asking then would ask about a monster whose
    // turn might never come (stunned, killed by a bleed, reshuffled by the new round), and take the
    // player's half-made choice away again.
    //
    // The engine's own signal that a turn has started is the selection state. Outside it, leave any
    // open question alone: don't open, don't cancel, don't let the watchdog run.
    const ActorSlot* const acting_now = g_controllers.At(static_cast<int>(cur_idx));
    if (g_answered_guid && (!acting_now || acting_now->guid != g_answered_guid)) {
        g_answered_guid = 0;                        // someone else's turn now
    }
    const bool answered = acting_now && g_answered_guid == acting_now->guid;
    const bool engine_choosing =
        (state == g_state_select_skill || state == g_state_select_targets) && !answered;
    const bool ask_now = !waits_for_us || engine_choosing;
    // THE QUESTION FOLLOWS THE TURN. A question asked about one monster stayed
    // pinned to it after that monster's turn passed without it acting (stunned):
    // the player answered for the Bone Arbalist while it was the Bone Soldier's
    // turn, and the Bone Soldier could never be commanded. With the engine
    // waiting on the acting monster, the acting monster is the only one to ask.
    if (waits_for_us && engine_choosing) {
        const unsigned asking_now = MonsterControlAskingGuid();
        const ActorSlot* acting = g_controllers.At(static_cast<int>(cur_idx));
        if (asking_now && acting && !acting->is_hero &&
            acting->controller == Controller::Local && acting->guid != asking_now) {
            Logf("MONSTER CONTROL: the question was on guid=%u but it is %s's turn -- "
                 "asking about the monster that is actually acting", asking_now,
                 acting->name[0] ? acting->name : "?");
            MonsterControlCancelAsking();
            MonsterControlForgetQueued(asking_now);
        }
    }
    // THE WATCHDOG: a turn nobody is being asked about.
    //
    // When the engine waits on us, the loop below runs exactly ONE iteration -- the acting monster
    // -- so any skip leaves no question open, nothing is queued, and the fight stops dead.
    //
    // This watches the outcome, whatever the cause: OUR monster is acting, it is alive, and nobody
    // has been asked. Then whatever is queued for it is wrong by definition -- the turn would have
    // consumed it already -- so drop it and let the question open. Worst case the player answers a
    // monster they had already answered for; the alternative is a dead session.
    //
    // Only in a selection state: during the monster's own attack animation the index still points
    // at it with nothing asked, and that is not a stall.
    // WHEN IT LOOKS: on the two events that throw away a question or leave an answer keyed to a
    // turn that is gone -- a player dropped, or the hold for a loading player ended. It arms on
    // those, lets the turn have one pass at the queue, and only then clears a queued answer the
    // turn still has not taken, with no question open. Never after a number of seconds.
    {
        static unsigned seen_drops = ~0u;            // constant init: no guard in this function
        if (seen_drops == ~0u) seen_drops = NetDropCount();
        static bool was_holding = false;
        const bool holding_now = BarrierHolding();
        if (NetDropCount() != seen_drops || (was_holding && !holding_now)) g_watch_armed = 2;
        seen_drops = NetDropCount();
        was_holding = holding_now;
    }
    if (waits_for_us && engine_choosing) {
        const ActorSlot* acting = g_controllers.At(static_cast<int>(cur_idx));
        // Not while the game stands still for a loading player: every monster's
        // turn waits then, on purpose, and nothing is asked.
        const bool ours = acting && !acting->is_hero &&
                          acting->controller == Controller::Local && !BarrierHolding();
        static unsigned watch_guid = 0;
        if (ours && ActorStillInBattle(battle, acting->actor)) {
            if (acting->guid != watch_guid) watch_guid = acting->guid;
            const bool asking = (MonsterControlAskingGuid() == acting->guid);
            if (g_watch_armed > 0 && --g_watch_armed == 0 && !asking &&
                HasQueuedDecision(acting->guid)) {
                Logf("MONSTER CONTROL: %s (guid=%u) still has an answer queued that its turn "
                     "did not take after a player left or the game resumed -- clearing it "
                     "and asking again",
                     acting->name[0] ? acting->name : "?", acting->guid);
                MonsterControlForgetQueued(acting->guid);
                MonsterControlCancelAsking();
            }
        } else {
            watch_guid = 0;
            g_watch_armed = 0;   // only an event during OUR monster's choice counts
        }
    } else {
        g_watch_armed = 0;
    }

    const int first_step = waits_for_us ? 0 : 1;
    const int last_step = !ask_now ? -1 : (waits_for_us ? 0 : n);
    for (int step = first_step; step <= last_step; ++step) {
        const int idx = (static_cast<int>(cur_idx) + step) % n;
        const ActorSlot* cand = g_controllers.At(idx);
        // WHY NO QUESTION WAS ASKED, said out loud.
        //
        // With the engine waiting on us this loop runs exactly ONE iteration --
        // the acting monster -- so any `continue` here ends it having asked
        // nothing. Nothing is then queued, the park path returns empty every
        // frame, and the turn sits forever: the guest cannot fight, and the log
        // stops dead after "turn belongs to ... LOCAL" with no reason given.
        // That is the state a player reports as "can't fight with guest at all",
        // and it cost two fights to find because the skip was silent.
        //
        // Logged once per monster so a livelock names its own cause.
        const char* why = nullptr;
        if (!cand) why = "no actor in that slot";
        else if (cand->is_hero) why = "it is a hero";
        else if (cand->controller != Controller::Local) why = "this side does not command it";
        else if (HasQueuedDecision(cand->guid)) why = "an answer is already queued for it";
        // THE ENGINE'S CLAIM BEATS OUR ROSTER. ActorStillInBattle exists because
        // SkillListOf calls a virtual function, and doing that on a freed actor
        // kills the process with no exception to catch -- a real risk for a
        // LOOK-AHEAD candidate, which may have died since the last rebuild.
        //
        // It is the wrong test for the monster acting RIGHT NOW. The engine is
        // sitting in skill selection for this actor; it does not do that for a
        // corpse. If our roster disagrees, our roster is stale -- and skipping
        // here means nobody is ever asked and the fight stops, which is worse
        // than the risk it was guarding against.
        else if (!(waits_for_us && idx == static_cast<int>(cur_idx)) &&
                 !ActorStillInBattle(battle, cand->actor)) {
            why = "it is no longer in the battle";
        }
        if (why) {
            // A hero's turn, or a creature the other side commands, is simply
            // not our turn -- saying so on every one wrote 13 lines a fight.
            // Only the reasons that could mean a skipped question are logged.
            const bool normal = cand && (cand->is_hero || cand->controller != Controller::Local);
            if (waits_for_us && !normal) {
                static unsigned said_for = 0;
                static const char* said_why = nullptr;
                const unsigned g = cand ? cand->guid : 0;
                if (g != said_for || why != said_why) {
                    said_for = g;
                    said_why = why;
                    Logf("MONSTER CONTROL: not asking about %s (guid=%u) -- %s",
                         (cand && cand->name[0]) ? cand->name : "?", g, why);
                }
            }
            continue;
        }

        const SkillList sl = SkillListOf(cand->actor);
        unsigned lm_all = 0;
        for (int k = 0; k < sl.count && k < 32; ++k) {
            unsigned lm = 0;
            if (SafeRead(sl.begin + static_cast<size_t>(k) * off::kSkillStride +
                         off::kSkill_LaunchRankMask, &lm) &&
                (lm & cand->rank_mask)) {
                lm_all |= (1u << k);
            }
        }
        MonsterControlTick(cand->guid, cand->name, cand->rank_mask,
                           sl.count, lm_all);
        break;
    }
    }
}

// Every frame while a turn is being chosen: whose it is, the turn alert, the hold on the
// hero panel, and the watch for a turn that can never arrive.
void WatchTheChoice(uintptr_t battle, int state) {
    // While a turn is parked in skill selection.
    if (state == g_state_select_skill || state == g_state_select_targets) {
        const ActorSlot* cur = (g_controllers.count() > 0)
            ? g_controllers.Current(battle) : nullptr;

        // A monster of ours is being waited on: hold the hero UI off until the
        // turn resolves. Narrow on purpose -- outside this window every call
        // goes through untouched, so ordinary rendering is unaffected.
        const bool ours = cur && !cur->is_hero && cur->controller == Controller::Local;
        SetMonsterTurnActive(PlayerControlledMonstersActive() && ours);

        // The autobattle flag is held down for a CLAIMED turn -- a monster
        // either player decides, or one of the other player's heroes. It goes
        // back the instant the turn is anything else, so the guest's own
        // autobattle behaviour outside these turns is unchanged.
        const bool claimed = cur && cur->controller != Controller::AI &&
                             (!cur->is_hero || cur->controller == Controller::Remote ||
                              HeroAiRetreatPending(cur->actor));
        if (!claimed || state != g_state_select_skill) RestoreAutobattle();

        // Answer the parked turn once its decision exists. Only in skill
        // selection: by target selection the engine has moved on.
        // [diag] fight_item test: this player uses an item on its first hero turn.
        if (!g_fight_item_used && state == g_state_select_skill && cur && cur->is_hero &&
            cur->controller == Controller::Local && CurrentRole() != Role::None) {
            g_fight_item_used = ItemSyncTestUseInFight(cur->actor);
        }
        bool hero_passing = false;
        if (state == g_state_select_skill && cur && cur->is_hero &&
            cur->controller == Controller::Local) {
            RetreatTestOnHostTurn(battle);
            // [diag] hero_pass=1 (host, testing only): every host hero passes its
            // turn -- the engine's own pass, a move to the rank it holds, the same
            // call the guest's Pass button makes for a monster. Passing costs
            // stress by the game's rule (passed_turn_stress_dmg) and lets the
            // monsters hit freely, so resolve checks, Death's Door and deaths come
            // from nothing but player choices.
            // [diag] hero_swap=1 (either side, testing only): each of this game's own
            // heroes steps one rank on its turn -- the engine's move, the same call
            // a player's click on a neighbour makes. Proves a guest's own moves.
            static int hero_pass = -1;
            static int hero_swap = 0;
            if (hero_pass < 0) {
                char ini[MAX_PATH] = {};
                GetModuleFileNameA(nullptr, ini, sizeof(ini));
                char* slash = strrchr(ini, '\\');
                if (slash) slash[1] = 0;
                strcat_s(ini, "ddcoop.ini");
                hero_pass = static_cast<int>(DdcIniInt("diag", "hero_pass", 0, ini));
                hero_swap = static_cast<int>(DdcIniInt("diag", "hero_swap", 0, ini));
                if (hero_pass) Logf("hero turn: TEST -- the host's heroes pass every turn");
                if (hero_swap) Logf("hero turn: TEST -- this game's heroes move one rank every turn");
            }
            static unsigned long swapped_at = ~0ul;
            static uintptr_t swapped_actor = 0;
            static unsigned long swap_refusals = 0;
            if (swap_refusals != g_moves_refused) {        // refused: a player would try again
                swap_refusals = g_moves_refused;
                swapped_actor = 0;
            }
            if (hero_swap && battle && (swapped_at != g_doattack_calls || swapped_actor != cur->actor)) {
                unsigned rm = 0;
                SafeRead(cur->actor + off::kActor_RankMask, &rm);
                int here = -1;
                for (int b = 0; b < 8 && here < 0; ++b) if (rm & (1u << b)) here = b;
                if (here >= 0) {
                    swapped_at = g_doattack_calls;
                    swapped_actor = cur->actor;
                    const int to = here < 3 ? here + 1 : here - 1;
                    NoteTurnAnswered(cur->actor, g_doattack_calls);
                    Logf("hero turn: %s moves from rank %d to rank %d (test)",
                         cur->name[0] ? cur->name : "?", here + 1, to + 1);
                    MoveSkillDetour(battle, cur->actor, to);
                    hero_passing = true;
                }
            }
            // Once per turn. A pass does not advance the decision clock, so the
            // clock alone would skip every hero after the first one to pass.
            static unsigned long passed_at = ~0ul;
            static uintptr_t passed_actor = 0;
            if (hero_pass && CurrentRole() == Role::Host &&
                (passed_at != g_doattack_calls || passed_actor != cur->actor)) {
                unsigned rm = 0;
                SafeRead(cur->actor + off::kActor_RankMask, &rm);
                int here = -1;
                for (int b = 0; b < 8 && here < 0; ++b) if (rm & (1u << b)) here = b;
                if (battle && here >= 0) {
                    passed_at = g_doattack_calls;
                    passed_actor = cur->actor;
                    NoteTurnAnswered(cur->actor, g_doattack_calls);
                    Logf("hero turn: %s passes (test)", cur->name[0] ? cur->name : "?");
                    MoveSkillDetour(battle, cur->actor, here);
                }
            }
            if (hero_pass && CurrentRole() == Role::Host) hero_passing = true;
        }
        // NOTHING TO DO: the engine's own pass (WantPassTurn), so the turn is a
        // decision every machine follows instead of a silent skip.
        if (state == g_state_select_skill && battle && cur && cur->is_hero &&
            cur->controller == Controller::Local && g_pass_actor == cur->actor &&
            g_pass_clock == DecisionClock()) {
            g_pass_actor = 0;
            unsigned rm = 0;
            SafeRead(cur->actor + off::kActor_RankMask, &rm);
            int here = -1;
            for (int b = 0; b < 8 && here < 0; ++b) if (rm & (1u << b)) here = b;
            if (here >= 0) {
                NoteTurnAnswered(cur->actor, g_doattack_calls);
                Logf("%s has no skill it can use and cannot move -- passes its turn",
                     cur->name[0] ? cur->name : "a hero");
                MoveSkillDetour(battle, cur->actor, here);
                hero_passing = true;
            }
        }
        // THE HERO AI'S MOVE, made as the Move button makes it: Actor_MoveSkill once
        // the engine is choosing targets for the Move skill the AI picked.
        int ai_move_to = -1;
        if (state == g_state_select_targets && battle && cur && cur->is_hero &&
            cur->controller == Controller::Local && HeroAiPendingMove(cur->actor, &ai_move_to)) {
            NoteTurnAnswered(cur->actor, g_doattack_calls);
            Logf("HERO AI: %s takes its move to rank %d", cur->name[0] ? cur->name : "?",
                 ai_move_to + 1);
            MoveSkillDetour(battle, cur->actor, ai_move_to);
            hero_passing = true;
        }
        if (state == g_state_select_targets && battle) MakeAutoMove(battle, cur);
        if (state == g_state_select_skill && !hero_passing) ParkTurnSkill(cur);
        if (state == g_state_select_skill && cur && !hero_passing) HeroAiPollTurn(battle, cur->actor);
        WatchForStall(state, cur);
        CheckPlayersInFight();
    } else {
        g_stall_text[0] = 0;
        SetMonsterTurnActive(false);
        RestoreAutobattle();
    }
}

// A fight loaded part way through is put on the turn the host's is on; turn_index follows.
void JoinTheTurn(uintptr_t battle, int state, unsigned& turn_index) {
    // A fight this guest has just loaded part way through: put it on the turn the
    // host's is on (see "A LOADED FIGHT RESUMES A TURN BACK"). Only at the loader's
    // own first state, before the engine has stepped the turn.
    if (g_apply_turn_place != kFightTurnNone) {
        const int place = g_apply_turn_place;
        g_apply_turn_place = kFightTurnNone;
        int n = 0;
        for (int i = 0; i < g_controllers.count(); ++i) {
            const int ix = g_controllers.slots()[i].index;
            if (ix + 1 > n) n = ix + 1;
        }
        const int want = (place == kFightTurnLast) ? n - 1 : place;
        if (CurrentRole() != Role::Guest || state != 46 || n <= 0 || want < 0 || want >= n) {
            Logf("battle: the loaded fight is at state %d with %d unit(s) and the host named "
                 "turn place %d -- left as loaded", state, n, place);
        } else if (static_cast<int>(turn_index) == want) {
            Logf("battle: the loaded fight is on the host's turn (place %d of %d)", want + 1, n);
        } else {
            bool ok = true;
            __try {
                *reinterpret_cast<volatile unsigned*>(battle + off::kBattle_CurrentActorIndex) =
                    static_cast<unsigned>(want);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                ok = false;
            }
            Logf("battle: the game loaded this fight on turn place %u of %d, the host's is on "
                 "%d -- %s (a loaded fight goes back a turn for each unit that died earlier "
                 "in the round)", turn_index + 1, n, want + 1,
                 ok ? "put on the host's turn" : "could NOT be corrected");
            if (ok) turn_index = static_cast<unsigned>(want);
        }
    }

    // DEVELOPER TEST ONLY ([diag] test_fix_desync_after_death=1, a guest): press FIX
    // DESYNC once, at the first choice where a unit that died this round has its
    // place in the turn order BEFORE the unit now choosing -- the one case in
    // which a loaded fight comes back a turn behind by the engine's own doing.
    if (CurrentRole() == Role::Guest && state == g_state_select_skill &&
        g_controllers.count() > 0) {
        static int want = -1;
        static bool done = false;
        if (want < 0) {
            char ini[MAX_PATH] = {};
            GetModuleFileNameA(nullptr, ini, sizeof(ini));
            char* slash = strrchr(ini, '\\');
            if (slash) slash[1] = 0;
            strcat_s(ini, "ddcoop.ini");
            want = static_cast<int>(
                DdcIniInt("diag", "test_fix_desync_after_death", 0, ini));
        }
        if (want > 0 && !done && g_clock_adopted) {
            int living_before = 0;
            for (int i = 0; i < g_controllers.count(); ++i) {
                if (g_controllers.slots()[i].index < static_cast<int>(turn_index)) ++living_before;
            }
            if (living_before < static_cast<int>(turn_index)) {
                done = true;
                Logf("resync: DEVELOPER TEST -- a unit died earlier this round (%d of the %u "
                     "places before this turn are living); the guest presses FIX DESYNC",
                     living_before, turn_index);
                SendResyncRequest(ResyncReason::Test);
            }
        }
    }
}

uint32_t Mix(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }

// A unit's active buffs and its bleed and blight as "how many:what", whatever their order.
int AppendBuffs(char* out, size_t cap, int w, uintptr_t actor) {
    uintptr_t v[2] = {};
    uint32_t n = 0, sum = 0;
    if (SafeCopy(actor + off::kActor_Buffs, v, sizeof(v)) && v[1] > v[0]) {
        for (uintptr_t b = v[0]; b + off::kBuff_Stride <= v[1] && n < 512; b += off::kBuff_Stride, ++n) {
            uint32_t type = 0, amount = 0, duration = 0, h = 2166136261u;
            char sub[0x40] = {};
            SafeRead(b + off::kBuff_StatType, &type);
            SafeCopy(b + off::kBuff_StatSubType, sub, sizeof(sub));
            SafeRead(b + off::kBuff_Amount, &amount);
            SafeRead(b + off::kBuff_Duration, &duration);
            h = Mix(Mix(Mix(h, type), amount), duration);
            if (type == static_cast<uint32_t>(off::kStat_StressOverTime)) {
                uint32_t kind = 0;
                SafeRead(b + off::kBuff_StressKind, &kind);
                h = Mix(h, kind);
            }
            for (int i = 0; i < 0x40 && sub[i]; ++i) h = Mix(h, static_cast<unsigned char>(sub[i]));
            sum += h;
        }
    }
    w = AppendF(out, cap, w, "/b%u:%08X", n, sum);
    n = sum = 0;
    v[0] = v[1] = 0;
    if (SafeCopy(actor + off::kActor_Dots, v, sizeof(v)) && v[1] > v[0]) {
        for (uintptr_t d = v[0]; d + off::kDot_Stride <= v[1] && n < 512; d += off::kDot_Stride, ++n) {
            uint32_t id = 0, duration = 0;
            SafeRead(d + off::kDot_EntryId, &id);
            SafeRead(d + off::kDot_Duration, &duration);
            sum += Mix(Mix(2166136261u, id), duration);
        }
    }
    return AppendF(out, cap, w, "/d%u:%08X", n, sum);
}

#ifdef DDCOOP_DEV
// [diag] test_spoil_load=1, a guest: right after the turn it took over from the host in a fight it
// loaded, one hero's buff lasts a round longer here. Nothing repairs that; the log scan must see it.
void TestSpoilLoad() {
    static int want = -1;
    if (want < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        if (char* slash = strrchr(ini, '\\')) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        want = static_cast<int>(DdcIniInt("diag", "test_spoil_load", 0, ini));
    }
    if (want <= 0 || !TurnTakenOver()) return;
    for (int i = 0; i < g_controllers.count(); ++i) {
        const ActorSlot& c = g_controllers.slots()[i];
        uintptr_t v[2] = {};
        if (!c.is_hero || !SafeCopy(c.actor + off::kActor_Buffs, v, sizeof(v)) || v[1] <= v[0]) continue;
        __try {
            *reinterpret_cast<volatile int32_t*>(v[0] + off::kBuff_Duration) += 1;
            Logf("turn dice: DEVELOPER TEST -- a buff of %s now lasts a round longer here", c.name);
            want = 0;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        return;
    }
}
#endif

// Developer log: everything about every unit that both games must agree on when a player is about to
// choose, in the order they act and in the host's numbering: health/stress/stun/affliction/virtue/
// buffs/bleed and blight@initiative. tools\desync_scan.py compares the lines.
void LogUnits(uintptr_t battle) {
#ifdef DDCOOP_DEV
    TestSpoilLoad();
#endif
    const ActorSlot* cur = g_controllers.Current(battle);
    uintptr_t arr = 0;
    SafeRead(battle + off::kBattle_ActorArray, &arr);
    char line[1600] = {};
    int w = 0;
    for (int i = 0; i < g_controllers.count() && w < 1400; ++i) {
        const ActorSlot& c = g_controllers.slots()[i];
        float hp = 0.0f, stress = 0.0f, stun = 0.0f, init = 0.0f;
        int32_t affliction = 0, virtue = 0;
        SafeRead(c.actor + off::kActor_CurrentHp, &hp);
        SafeRead(c.actor + off::kActor_Stunned, &stun);
        if (c.is_hero) {
            SafeRead(c.actor + off::kHero_Stress, &stress);
            SafeRead(c.actor + off::kHero_Affliction, &affliction);
            SafeRead(c.actor + off::kHero_Virtue, &virtue);
        }
        if (arr) SafeRead(arr + static_cast<uintptr_t>(c.index) * off::kBattleActorEntryStride + 8, &init);
        w = AppendF(line, sizeof(line), w, " %u=%.2f/%.2f/%.0f/%d/%d", ToWireGuid(c.guid), hp, stress, stun, affliction, virtue);
        w = AppendBuffs(line, sizeof(line), w, c.actor);
        w = AppendF(line, sizeof(line), w, "@%.3f", init);
    }
    LogV("units: action %lu, turn of %u:%s", g_doattack_calls, cur ? ToWireGuid(cur->guid) : 0u, line);
}

// Developer log: every unit's health at the points where all games can be compared.
void LogWhereTheFightStands(int state, unsigned turn_index) {
    // WHERE THIS FIGHT STANDS, in one line (verbose): the action count, whose turn,
    // every unit's health, and -- on the host -- when the raid save was last written.
    // Comparing the host's line at a bs_save with a guest's first line after it has
    // loaded that save says what the save really holds.
    if (state == 45 || state == 46 || state == 47 || state == g_state_select_skill) {
        char hp[400] = {};
        int w = 0;
        for (int i = 0; i < g_controllers.count() && w < 360; ++i) {
            const ActorSlot& c = g_controllers.slots()[i];
            float v = 0.0f;
            SafeRead(c.actor + off::kActor_CurrentHp, &v);
            w = AppendF(hp, sizeof(hp), w, " %u=%.0f", c.guid, v);
        }
        char when[48] = "";
        if (CurrentRole() == Role::Host) {
            char root[MAX_PATH] = {};
            char path[MAX_PATH] = {};
            WIN32_FILE_ATTRIBUTE_DATA fa{};
            if (CoopRoot(root, sizeof(root)) && CurrentCampaignSlot() >= 0) {
                sprintf_s(path, sizeof(path), "%s\\profile_%d\\persist.raid.json", root,
                          CurrentCampaignSlot());
                if (GetFileAttributesExA(path, GetFileExInfoStandard, &fa)) {
                    SYSTEMTIME utc{}, st{};
                    FileTimeToSystemTime(&fa.ftLastWriteTime, &utc);
                    SystemTimeToTzSpecificLocalTime(nullptr, &utc, &st);
                    sprintf_s(when, sizeof(when), "  raid save written %02d:%02d:%02d.%03d",
                              st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
                }
            }
        }
        LogV("fight stands: state %d, action %lu, turnIdx %u, health%s%s", state,
             g_doattack_calls, turn_index, hp, when);
        if (state == g_state_select_skill) LogUnits(CurrentBattle());
    }
}

// The fight is created, a turn starts, a turn is over: what happens once at each.
void OnMilestone(int state) {
    int tell_at = 4;                                    // bs_after_create_wait_for_transition
#ifdef DDCOOP_DEV
    // [diag] test_late_surprise=1, host: the monsters are surprised, and the guests hear of it
    // only once the host is past its own check -- a host that was slow to load.
    static int late = -1;
    if (late < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        if (char* slash = strrchr(ini, '\\')) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        late = static_cast<int>(DdcIniInt("diag", "test_late_surprise", 0, ini));
    }
    if (late && CurrentRole() == Role::Host) {
        tell_at = 9;                                    // its surprise screen is over
        if (state == 4 && !g_battle_dumped_this_battle) {
            __try { *reinterpret_cast<volatile int*>(CurrentBattle() + kBattle_Surprise) = 2; }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
            Logf("surprise: DEVELOPER TEST -- the monsters are surprised, and the guests are told late");
        }
    }
#endif
    if (state == tell_at && !g_battle_dumped_this_battle) {
        g_battle_dumped_this_battle = true;
        DumpBattleObject();
        if (CurrentRole() == Role::Host && NetPeerConnected()) {
            int surprise = -1;
            if (SafeRead(CurrentBattle() + kBattle_Surprise, &surprise) &&
                surprise >= 0 && surprise <= 2) {
                BattleSurpriseMsg m{};
                m.surprise = surprise;
                SendBattleSurprise(m);
                Logf("surprise: this battle has %s -- telling the guest",
                     SurpriseName(surprise));
            }
        }
    }
    if (state == 28 && !g_stats_dumped_this_battle && g_controllers.count() > 0) {  // bs_turn_start
        g_stats_dumped_this_battle = true;
        DumpHeroStats();
    }
    if (state == 47 && g_outcome_pending) {   // bs_prepare_next_turn
        g_outcome_pending = false;
        CheckOutcome(g_outcome_seq);
    }
}

// By the state's name: what a hero is doing, the end of a turn, and the table of actors built
// anew at every choice and after a death (they move between ranks during a fight).
void FollowTheTurn(uintptr_t battle, const char* name, unsigned turn_index) {
    // Broad snapshot instead of one hypothesis per run.
    //
    // Two sweeps have now failed to identify the target, but each taught
    // something: battle+0x230 is the ACTING actor (cycles in initiative order),
    // battle+0x038 is the constant monster party, and battle+0x218 shows the
    // Prince pointing at itself on its own turn, so none of them is it.
    //
    // Rather than guess again one field at a time, dump everything that could
    // possibly encode a target -- every actor-pointer match, every small buffer
    // of actor pointers, and the raw bytes of the region where they cluster --
    // to a separate file, tagged with the acting actor. Offline, two turns with
    // visibly different targets can then be diffed to find the field that
    // tracks it.
    //
    // Actors are identified by POINTER, not array index: the same Swine Prince
    // showed up as index 3 and index 5 in one fight, because the array is
    // initiative-ordered and initiative is re-rolled every round. That also
    // settles a design question -- the wire format cannot send an array index.
    if (g_rtti && strcmp(name, "bs_turn_do_skill") == 0 && g_controllers.count() > 0) {
        const ActorSlot* cur = g_controllers.Current(battle);
        // The HOST-side hero seam.
        //
        // A player using the UI takes the dispatcher's OTHER branch --
        //     if (battle->skillIdOverride == -1) skill = actor->parked_0x8E0;
        // -- so FUN_14059dfc0 is never called and there is nothing to intercept.
        // The choice instead lands in Actor+0x8E0. If it is readable here with
        // the id of the skill the player actually picked, that is the host's
        // observation point, and hero decisions can cross the wire without the
        // host having to run autobattle.
        uintptr_t parked = 0;
        int parked_id = 0;
        bool have_parked = false;
        if (cur && SafeRead(cur->actor + off::kActor_ParkedSkill, &parked) && parked) {
            have_parked = SafeRead(parked + off::kSkill_Id, &parked_id);
        }
        LogV("   [do_skill] turnIdx=%u acting=%s (%p)  parked[0x8E0]=%p id=%s%d", turn_index,
             cur ? (cur->name[0] ? cur->name : "hero") : "?",
             cur ? reinterpret_cast<void*>(cur->actor) : nullptr,
             reinterpret_cast<void*>(parked), have_parked ? "" : "n/a:", parked_id);

    }

    // A turn that has ended is no longer answered -- the same monster may act
    // again (two turns a round), and that turn is a new question.
    if (g_rtti && strcmp(name, "bs_after_turn") == 0) g_answered_guid = 0;

    // Rebuild at each decision point: actors move between ranks mid-battle, so
    // a table cached at battle start would go stale and mis-report legality.
    //
    // The death states rebuild too. A turn that ends in a death never reaches
    // the selection states -- the engine skips from the death check to
    // bs_after_turn -- so without these the table would carry the corpse until
    // some later turn happened to run to completion.
    if (g_rtti && (strcmp(name, "bs_turn_select_skill") == 0 ||
                   strcmp(name, "bs_turn_select_targets") == 0 ||
                   strcmp(name, "bs_before_turn_DOT_check_for_death") == 0 ||
                   strcmp(name, "bs_after_turn_check_for_death_results") == 0 ||
                   strcmp(name, "bs_after_turn") == 0)) {
        const bool selecting = (strcmp(name, "bs_turn_select_skill") == 0 ||
                                strcmp(name, "bs_turn_select_targets") == 0);
        if (g_controllers.Build(battle, *g_rtti)) {
            GuidMapObserveLocal(g_controllers);
            GuidMapSendIfHost(g_controllers);
            const ActorSlot* cur = g_controllers.Current(battle);
            // Only a selection state is about whose turn it is. Saying it at a
            // death check would read as a turn that is not happening.
            if (cur && selecting) {
                Logf("   turn belongs to [%d] %s (%s) -> %s", cur->index,
                     cur->name[0] ? cur->name : "?", cur->is_hero ? "hero" : "monster",
                     ControllerName(cur->controller));
            }
            // TURN ALERT (hero_say.h): this player's turn, with others connected.
            // Keyed by the decision clock: the clock moves with each action, so
            // the target-selection state of the same turn says nothing twice.
            if (cur && strcmp(name, "bs_turn_select_skill") == 0) {
                const unsigned turn_key = static_cast<unsigned>(g_doattack_calls) * 16u +
                                          static_cast<unsigned>(cur->index & 15) + 1u;
                NoteTurn(cur->actor, ActorSeat(*cur), turn_key);
                if (NetPeerConnected() && cur->controller == Controller::Local) {
                    TurnAlert(cur->actor, turn_key);
                }
            }
            // THE TURN ORDER, whenever it changes: every actor in initiative order
            // with its stun value. Two co-op fights have parted with identical
            // decisions and identical dice, one side giving a turn the other did
            // not; comparing this line from both logs names the actor at once.
            if (selecting) {
                // With each actor's INITIATIVE (the float in its 0x18-byte entry,
                // after the actor pointer -- FUN_14059cbd0 pushes {actor, roll +
                // speed * k, ...}). A fight parted on 2026-10-04 with two pairs of
                // actors swapped at a round's roll; the values say whether one side
                // rolled a different number (speed/RNG) or two equal numbers were
                // sorted differently (a tie -- the engine's sort is not stable).
                char order[600] = {};
                int w = 0;
                uintptr_t arr = 0;
                SafeRead(battle + off::kBattle_ActorArray, &arr);
                for (int i = 0; i < g_controllers.count() && w < 560; ++i) {
                    const ActorSlot& c = g_controllers.slots()[i];
                    float stun = 0.0f;
                    SafeRead(c.actor + kActor_Stunned, &stun);    // "stunned"
                    float init = 0.0f;
                    if (arr) SafeRead(arr + static_cast<uintptr_t>(c.index) * off::kBattleActorEntryStride + 8, &init);
                    w = AppendF(order, sizeof(order), w,
                                  "%s[%d]%s(%u)=%.3f%s", i ? " " : "", c.index,
                                  c.name[0] ? c.name : "?", c.guid, init,
                                  stun != 0.0f ? "*stun" : "");
                }
                static char last_order[600] = {};
                if (strcmp(order, last_order) != 0) {
                    strncpy_s(last_order, order, _TRUNCATE);
                    Logf("   turn order: %s", order);
                }
            }
            // Log whenever the board CHANGES, not just once.
            //
            // A one-shot dump made it impossible to answer whether a knockback
            // actually displaced anyone: Rampart produced no MOVE line, and with
            // a single table in the log there was no way to tell "the engine
            // moved them by another route" from "nothing moved at all". Rank
            // changes are also exactly what a desync looks like, so this is
            // worth having permanently.
            unsigned sig = 0;
            for (int i = 0; i < g_controllers.count(); ++i) {
                const ActorSlot& c = g_controllers.slots()[i];
                sig = sig * 31u + c.guid * 8u + c.rank_mask;
            }
            // Published on EVERY rebuild, not only when the board changes.
            //
            // This sat inside the rank-signature check, so the panel stayed
            // empty until something moved -- which meant it appeared AFTER the
            // first turn it was needed for. The player had to answer that one
            // blind, which is precisely the problem the panel exists to solve.
            //
            // Publish every monster this side commands, with its skills, while
            // the game is RUNNING. The prompt panel could only draw while the
            // game was paused, and a paused game cannot present a clean frame.
            // Showing it during normal play means it has already been read by
            // the time the turn arrives.
            OwnedMonsters owned{};
            for (int i = 0; i < g_controllers.count() &&
                            owned.count < kMaxOwnedMonsters; ++i) {
                const ActorSlot& c = g_controllers.slots()[i];
                if (c.is_hero || c.controller != Controller::Local) continue;

                MonsterPrompt& mp = owned.entries[owned.count];
                mp = MonsterPrompt{};
                strncpy_s(mp.name, c.name[0] ? c.name : "monster", _TRUNCATE);
                mp.rank_mask = c.rank_mask;

                const SkillList sl = SkillListOf(c.actor);
                mp.count = (sl.count < kMaxPromptSkills) ? sl.count : kMaxPromptSkills;
                for (int k = 0; k < mp.count; ++k) {
                    const uintptr_t sk = sl.begin + static_cast<size_t>(k) * off::kSkillStride;
                    int32_t id = 0; unsigned lm = 0, tm = 0; char nt = 0;
                    SafeRead(sk + off::kSkill_Id, &id);
                    SafeRead(sk + off::kSkill_LaunchRankMask, &lm);
                    SafeRead(sk + off::kSkill_TargetRankMask, &tm);
                    SafeRead(sk + off::kSkill_NeedsTargets, &nt);
                    mp.skills[k].id = id;
                    mp.skills[k].launch_mask = lm;
                    mp.skills[k].target_mask = tm;
                    mp.skills[k].needs_targets = (nt != 0);
                    mp.skills[k].legal = (lm & c.rank_mask) != 0;
                }
                mp.chosen = -1;
                // Phase 0 of the monster UI: find the fields it needs. Costs
                // nothing unless [diag] struct_dump=1, and writes once per kind.
                DumpMonsterStructs(c.actor, sl.begin, sl.count, mp.name);
                ++owned.count;
            }
            SetOwnedMonsters(owned);

            // Phase 1 of the monster UI: the same walk, published as something
            // that can be DRAWN rather than merely obeyed. The prompt record
            // above answers "may this skill be used"; this one answers "what is
            // this creature, what is it called, how hurt is it, what are its
            // skills called, and who can it reach".
            {
                MonsterViewData view{};
                for (int i = 0; i < g_controllers.count(); ++i) {
                    const ActorSlot& c = g_controllers.slots()[i];
                    if (c.is_hero) {
                        if (view.hero_count < kViewHeroes &&
                            ReadHeroView(c.actor, c.guid, c.rank_mask, c.name,
                                         &view.heroes[view.hero_count])) {
                            ++view.hero_count;
                        }
                    } else if (c.controller == Controller::Local &&
                               view.monster_count < kViewMonsters) {
                        if (ReadMonsterView(c.actor, c.guid, c.rank_mask, c.name,
                                            &view.monsters[view.monster_count])) {
                            ++view.monster_count;
                        }
                    }
                }
                SetMonsterViewData(view);
            }

            // Ask about the monster acting NEXT, while the game is still
            // running. Scanning forward from the current actor -- wrapping once
            // -- finds the next one this side commands. If initiative shifts
            // before the turn arrives the queued answer simply will not match
            // its guid and the blocking prompt takes over, so a wrong guess
            // costs nothing.

            static unsigned last_sig = 0;
            if (sig != last_sig) {
                last_sig = sig;
                g_controllers.Log();
            }

        }
    }
}

void PollBattleState() {
    ApplyHallwayMoves();
    if (g_host_surprise >= 0) {
        if (PeerInBattle()) {
            g_host_surprise_seen_fight = true;
        } else if (g_host_surprise_seen_fight) {
            g_host_surprise = -1;              // that fight is over on the host
        }
    }
    if (PlayerControlledMonstersActive()) EnsureGuestAutobattle();

    // Not g_last_battle: that only exists once the monster AI has run, and the
    // whole point is to keep seeing the battle when it does not.
    const uintptr_t battle = CurrentBattle();
    if (!battle) return;

    // An address is not a fight.
    //
    // CurrentBattle() reads the engine's global, and the Battle is an inline
    // sub-object of a holder that lives for the whole process -- so it has a
    // perfectly valid address in town, on the map and between fights, holding
    // whatever the last battle left in it. Only the state field says whether a
    // fight is actually running. Without this the mod would happily build a
    // controller table out of the previous battle's corpses.
    int state = 0;
    if (!SafeRead(battle + off::kBattle_State, &state)) return;
    if (state <= 0 || state >= off::kBattleStateCount) {
        OnFightOver();
        return;
    }
    if (!g_battle_live) {
        OnFightBegins();
    }
    g_battle_live = true;
    AdoptHostClock();
    ApplyHostSurprise(battle, state);

    // Ask about monsters from the MOMENT a battle exists, every frame.
    //
    // The question used to be raised only at a turn boundary, which gave the
    // player the gap between two turns to answer in -- often under a second --
    // so four turns in ten still arrived unanswered and had to block. Asking
    // continuously means the whole round can be queued during the quiet stretch
    // at the start of a battle, and a turn that is already answered never pauses
    // the game at all.
    //
    // The table is built on demand here for the same reason: it is normally
    // rebuilt at a decision point, which is too late to ask anything before the
    // first turn.
    //
    // Not before initiative is rolled, though. The actor array is empty during
    // creation, and a table built from it would be empty-but-nonzero -- built
    // once, never rebuilt, wrong for the rest of the fight.
    if (g_controllers.count() == 0 && g_rtti && g_state_roll_initiative >= 0 &&
        state >= g_state_roll_initiative) {
        g_controllers.Build(battle, *g_rtti);
        GuidMapObserveLocal(g_controllers);
        GuidMapSendIfHost(g_controllers);
    }
    // Every frame, not only when the table is rebuilt: a player who arrives while
    // a turn is waiting for them must get the numbering before that turn can move.
    if (g_controllers.count() > 0) GuidMapSendIfHost(g_controllers);

    OfferMonsterTurns(battle, state);

    // Poll the player's answer EVERY frame, before anything else returns early.
    //
    // The question is published at a turn boundary, but input was only read
    // inside blocking waits -- so during normal play there was nothing listening
    // and the answer usually could not be given before the turn arrived. Four of
    // ten questions were answered in time; the rest fell through to blocking.
    MonsterControlPollInput();
    HoverProbeTick(g_controllers);

    // Discard answers for monsters that will never act on them. A completed
    // answer leaves no question behind, so cancelling the question does not
    // cover this case and stale entries would accumulate.
    if (g_controllers.count() > 0) {
        unsigned live[16];
        int n_live = 0;
        for (int i = 0; i < g_controllers.count() && n_live < 16; ++i) {
            const ActorSlot& c = g_controllers.slots()[i];
            if (!c.is_hero && c.controller == Controller::Local) live[n_live++] = c.guid;
        }
        MonsterControlPruneQueued(live, n_live);
    }

    WatchTheChoice(battle, state);

    // (The "battle poll survived state N" breadcrumb for the fight-end crash lived here until
    // 2026-12-09; that crash was fixed 10-24 and CrashStep now records the same.)

    if (state == g_last_state) return;

    if (state < 0 || state >= off::kBattleStateCount) return;
    g_last_state = state;

    const char* name = "?";
    if (g_state_names) {
        const char* n = g_state_names[state];
        if (n && !IsBadReadPtr(n, 1)) name = n;
    }
    unsigned turn_index = 0;
    char over = 0, side_a = 0, side_b = 0;
    SafeRead(battle + off::kBattle_CurrentActorIndex, &turn_index);
    SafeRead(battle + off::kBattle_UseParkedSkill, &over);
    SafeRead(battle + off::kBattle_SideFlagA, &side_a);
    SafeRead(battle + off::kBattle_SideFlagB, &side_b);

    // The encounter, in the engine's own vocabulary.
    //
    // Display names cannot describe a fight to the other machine -- the engine
    // takes identifiers. Logged once per battle so the mapping can be read off
    // ("Bone Rabble" -> whatever the class actually is) before anything is sent.
    if (state == g_state_select_skill && !g_named_this_battle &&
        g_controllers.count() > 0) {
        g_named_this_battle = true;
        for (int i = 0; i < g_controllers.count(); ++i) {
            const ActorSlot& c = g_controllers.slots()[i];
            if (c.is_hero || !ActorStillInBattle(battle, c.actor)) continue;
            char cls[64] = {};
            ActorClassName(c.actor, cls, sizeof(cls));
            Logf("encounter: \"%s\" -> class \"%s\"", c.name, cls[0] ? cls : "?");
        }
    }

    // A turn's start, before the engine ticks it: bleed, blight and Death's Door from the host's
    // dice (turn_dice_sync.cpp).
    if (strcmp(name, "bs_before_turn_DOT") == 0) TurnDiceOnTurnStart(turn_index);
    LogV("state -> %-38s (%2d)  turnIdx=%u override=%d sideA=%d sideB=%d  rng=%d",
         name, state, turn_index, static_cast<int>(over),
         static_cast<int>(side_a), static_cast<int>(side_b), BattleStreamState());
    if (state == 45) {                       // bs_save: this turn is in the save now
        g_save_seen = true;
        g_save_turn_index = turn_index;
        g_roll_since_save = false;
        LoadMemoryOnSave();
    } else if (state == g_state_roll_initiative) {
        g_roll_since_save = true;
    }
    JoinTheTurn(battle, state, turn_index);
    LoadMemoryOnFightStep();
    if (g_clock_adopted) TurnDiceCheckLoadedFight();

    LogWhereTheFightStands(state, turn_index);
    OnMilestone(state);

    FollowTheTurn(battle, name, turn_index);
}

bool InstallBattleProbe(const Resolver& res, const RttiIndex& rtti, int force_skill_index,
                        int force_target_index, int gate_ms, bool hero_substitute,
                        bool nonblocking) {
    g_rtti = &rtti;
    g_force_target_index = force_target_index;
    g_force_skill_index = force_skill_index;
    g_gate_ms = gate_ms;
    g_hero_substitute = hero_substitute;
    g_nonblocking = nonblocking;
    g_module_base = res.module_base();
    SetPlayerMonsterTable(&g_controllers);
    const uintptr_t fn = res.ResolveByStringAnchor(kAnchor);
    if (!fn) {
        Logf("battle probe: could not resolve Battle::GetMonsterAISelectSkill");
        return false;
    }
    // Whichever probe installs first has to bring MinHook up; the others get
    // MH_ERROR_ALREADY_INITIALIZED, which is success as far as we care.
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) {
        Logf("battle probe: MH_Initialize failed (%d)", static_cast<int>(init));
        return false;
    }

    void* orig = nullptr;
    if (MH_CreateHook(reinterpret_cast<void*>(fn), reinterpret_cast<void*>(&Detour), &orig) != MH_OK ||
        MH_EnableHook(reinterpret_cast<void*>(fn)) != MH_OK) {
        Logf("battle probe: hook failed");
        return false;
    }
    g_original = reinterpret_cast<GetMonsterSkillFn>(orig);

    // The hero-side selector shares this anchor with the monster one, so walk
    // the references until a DIFFERENT function turns up rather than trusting a
    // hardcoded index -- the order of references is not something to rely on
    // across a rebuild.
    for (size_t which = 1; which < 8; ++which) {
        const uintptr_t cand = res.ResolveByStringAnchor(kAnchor, which);
        if (!cand || cand == fn) continue;
        // cand is GetNetworkAISelectSkill, used only to locate the hero autobattle selector: that
        // is the .pdata entry immediately BEFORE it. Found from a string-anchored address, so it
        // moves with the build.
        // Step back over the alignment padding between functions: cand-1 lands in the gap, where
        // .pdata has no entry, so a single step back finds nothing.
        uintptr_t auto_fn = 0;
        for (uintptr_t back = 1; back <= 64 && !auto_fn; ++back) {
            const uintptr_t f = res.FunctionContaining(cand - back);
            if (f && f != cand) auto_fn = f;
        }
        if (!auto_fn || auto_fn == fn) {
            Logf("hero autoselect probe: no function found before rva 0x%llX "
                 "(got 0x%llX)",
                 static_cast<unsigned long long>(cand - res.module_base()),
                 static_cast<unsigned long long>(auto_fn ? auto_fn - res.module_base() : 0));
        }
        if (auto_fn && auto_fn != fn && auto_fn != cand) {
            void* auto_orig = nullptr;
            if (MH_CreateHook(reinterpret_cast<void*>(auto_fn),
                              reinterpret_cast<void*>(&AutoSelectDetour), &auto_orig) == MH_OK &&
                MH_EnableHook(reinterpret_cast<void*>(auto_fn)) == MH_OK) {
                g_auto_original = reinterpret_cast<AutoSelectFn>(auto_orig);
                {
                    char ini[MAX_PATH] = {};
                    GetModuleFileNameA(nullptr, ini, sizeof(ini));
                    char* slash = strrchr(ini, '\\');
                    if (slash) slash[1] = 0;
                    strcat_s(ini, "ddcoop.ini");
                    InstallHeroAi(res.module_base(), auto_fn,
                                  static_cast<int>(DdcIniInt("diag", "hero_ai", 0, ini)));
                }
                Logf("hero auto-battle selector hooked  rva=0x%llX",
                     static_cast<unsigned long long>(auto_fn - res.module_base()));
            } else {
                Logf("hero autoselect probe: hook failed at rva 0x%llX",
                     static_cast<unsigned long long>(auto_fn - res.module_base()));
            }
        }
        break;
    }

    // The skill-execution family, resolved from the lambdas each method defines
    // rather than from string anchors. Attacks and friendly skills go through
    // DIFFERENT functions -- hooking only the first silently drops every heal,
    // buff and guard.
    struct { const char* needle; void* detour; void** orig; const char* label; } kFamily[] = {
        { "Actor_DoAttackSkill",   reinterpret_cast<void*>(&DoAttackSkillDetour),
          reinterpret_cast<void**>(&g_doattack_original), "attacks" },
        { "Actor_DoSkillFriendly", reinterpret_cast<void*>(&DoFriendlyDetour),
          reinterpret_cast<void**>(&g_friendly_original), "heals/buffs" },
        { "Actor_DoTeleportSkill", reinterpret_cast<void*>(&DoTeleportDetour),
          reinterpret_cast<void**>(&g_teleport_original), "teleports" },
        { "Actor_MoveSkill", reinterpret_cast<void*>(&MoveSkillDetour),
          reinterpret_cast<void**>(&g_move_original), "movement" },
    };
    for (const auto& e : kFamily) {
        const uintptr_t target = ResolveByLambdaFamily(res, rtti, e.needle);
        if (!target) continue;
        void* orig = nullptr;
        if (MH_CreateHook(reinterpret_cast<void*>(target), e.detour, &orig) == MH_OK &&
            MH_EnableHook(reinterpret_cast<void*>(target)) == MH_OK) {
            *e.orig = orig;
            Logf("decision probe ON  Battle::%s rva=0x%llX (%s)", e.needle,
                 static_cast<unsigned long long>(target - res.module_base()), e.label);
        } else {
            Logf("decision probe: hook failed for %s at rva 0x%llX", e.needle,
                 static_cast<unsigned long long>(target - res.module_base()));
        }
    }

    // The target selector, the other half of monster control.
    InstallTargetProbe(res, g_controllers, g_force_target_index);

    // The state names are a pointer table; find it from its first member.
    const uintptr_t bs_none = res.FindString("bs_none");
    const uintptr_t slot = bs_none ? res.FindPointerTo(bs_none) : 0;
    if (slot) {
        g_state_names = reinterpret_cast<const char**>(slot);
        Logf("battle state names table @ rva 0x%llX (\"%s\" is entry 0)",
             static_cast<unsigned long long>(slot - res.module_base()), g_state_names[0]);

        // Resolve the two decision states BY NAME rather than hardcoding 29/30.
        // The gate keys off these, and a shifted index after a patch would mean
        // gating the wrong moment -- either blocking a player during their own
        // turn or letting them act during someone else's.
        for (int i = 0; i < off::kBattleStateCount; ++i) {
            const char* n = g_state_names[i];
            if (!n || IsBadReadPtr(n, 1)) continue;
            if (strcmp(n, "bs_turn_select_skill") == 0)   g_state_select_skill = i;
            if (strcmp(n, "bs_turn_select_targets") == 0) g_state_select_targets = i;
            if (strcmp(n, "bs_turn_start") == 0)          g_state_turn_start = i;
            // The engine's own spelling, typo included.
            if (strcmp(n, "bs_roll_initative") == 0)      g_state_roll_initiative = i;
        }
        Logf("decision states: bs_turn_select_skill=%d bs_turn_select_targets=%d "
             "bs_roll_initative=%d",
             g_state_select_skill, g_state_select_targets, g_state_roll_initiative);
    } else {
        Logf("battle state names table not found (states will log as numbers)");
    }
    Logf("battle probe ON  Battle::GetMonsterAISelectSkill rva=0x%llX  (%s)",
         static_cast<unsigned long long>(fn - res.module_base()),
         g_force_skill_index >= 0 ? "*** FORCING MONSTER SKILLS ***" : "read-only");
    return true;
}

uintptr_t LastBattle() { return g_last_battle; }

unsigned long DecisionClock() { return g_doattack_calls; }

// NOTHING THIS MONSTER HAS CAN BE USED RIGHT NOW (every skill out of rank or with
// nothing to hit), by the engine's own test. Such a turn is not a decision: the
// engine's brain passes it. Claiming it anyway made the guest's auto-battle ask
// the brain every frame for a skill it could not give, while the host waited 90 s
// for a decision that could never be sent. Both machines see the same board, so
// both decline the claim and both pass. True when the check is unavailable, so a
// build without it keeps the old behaviour.
bool MonsterHasUsableSkill(uintptr_t battle, uintptr_t actor) {
    if (!battle || !actor || !HeroAiAvailable()) return true;
    const SkillList sl = SkillListOf(actor);
    if (!sl.begin || sl.count <= 0) return true;
    for (int i = 0; i < sl.count; ++i) {
        const uintptr_t sk = sl.begin + static_cast<size_t>(i) * off::kSkillStride;
        if (EngineSkillUsable(battle, actor, sk)) return true;
    }
    return false;
}
unsigned long BattleStartClock() { return g_battle_start_clock; }

// The unit the turn gate is blocked on inside the engine (action.cpp), or 0. The
// battle state while it blocks is whatever the engine's selector was called in,
// which is not always a "choosing" state -- so the gate says it outright.
unsigned g_blocked_on = 0;
void SetBlockedOnRemote(unsigned guid) { g_blocked_on = guid; }

uint8_t CurrentTurnReport() {
    if (!g_battle_live || g_controllers.count() <= 0) return kTurnBusy;
    // Until a guest numbers this fight's actions the host's way, its count means
    // nothing to anyone else (AdoptHostClock).
    if (CurrentRole() == Role::Guest && !g_clock_adopted) return kTurnBusy;
    // Blocked at the gate, but with that unit's move in hand: it will play by
    // itself (run7: "waiting" here made the host call a split fight).
    if (g_blocked_on) return RemoteDecisionInHand(g_blocked_on) ? kTurnBusy : kTurnWaiting;
    const uintptr_t battle = CurrentBattle();
    int state = 0;
    if (!battle || !SafeRead(battle + off::kBattle_State, &state)) return kTurnBusy;
    if (state != g_state_select_skill && state != g_state_select_targets) return kTurnBusy;
    const ActorSlot* cur = g_controllers.Current(battle);
    if (!cur) return kTurnBusy;
    NoteActingUnit(cur->guid);
    // A monster with nothing it can use is nobody's decision: the engine passes it on
    // every machine. Reported as "waiting" for the one frame before this
    // game's brain passed it, it made a guest that had already passed it call a stall.
    if (!cur->is_hero && !MonsterHasUsableSkill(battle, cur->actor)) return kTurnBusy;
    if (cur->controller == Controller::Local) return kTurnDeciding;
    if (cur->controller != Controller::Remote) return kTurnBusy;          // the game's AI
    if (!SeatMayAnswer(*cur)) return kTurnBusy;      // nobody to wait for: decided here
    return RemoteDecisionInHand(cur->guid) ? kTurnBusy : kTurnWaiting;
}

unsigned CurrentActingGuid() {
    if (!g_battle_live || g_controllers.count() <= 0) return 0;
    if (g_blocked_on) return g_blocked_on;
    const uintptr_t battle = CurrentBattle();
    int state = 0;
    if (!battle || !SafeRead(battle + off::kBattle_State, &state)) return 0;
    if (state != g_state_select_skill && state != g_state_select_targets) return 0;
    const ActorSlot* cur = g_controllers.Current(battle);
    return cur ? cur->guid : 0;
}
void NoteJoiningFightInProgress(int fight_turn) {
    g_joining_fight = true;
    g_join_turn_place = fight_turn;
}

int BattleSavedTurnPlace() {
    if (!g_battle_live || !g_save_seen || g_controllers.count() <= 0) return kFightTurnNone;
    // A new round's order has been rolled since: the save holds the old round with
    // its last turn finished, and the order here is no longer the one it holds.
    if (g_roll_since_save) return kFightTurnLast;
    const ActorSlot* slots = g_controllers.slots();
    const int count = g_controllers.count();
    // The unit whose turn the save closed, if it is still alive...
    int at = -1;
    for (int i = 0; i < count; ++i) {
        if (slots[i].index == static_cast<int>(g_save_turn_index)) at = slots[i].index;
    }
    int back = 0;
    if (at < 0) {
        // ...else the one before the unit the fight stands on now.
        const ActorSlot* cur = g_controllers.Current(CurrentBattle());
        if (!cur) return kFightTurnNone;
        at = cur->index;
        back = 1;
    }
    int place = 0;
    for (int i = 0; i < count; ++i) {
        if (slots[i].index < at) ++place;
    }
    place -= back;
    return place >= 0 ? place : kFightTurnNone;
}

uintptr_t HeroSkillById(uintptr_t actor, int32_t skill_id) { return FindHeroSkillById(actor, skill_id); }

unsigned BattleLivingPlace(unsigned turn_index) {
    const uintptr_t battle = CurrentBattle();
    uintptr_t begin = 0;
    if (!battle || !SafeRead(battle + off::kBattle_ActorArray, &begin) || !begin) return turn_index;
    unsigned place = 0;
    for (unsigned i = 0; i < turn_index && i < 64; ++i) {
        uintptr_t actor = 0;
        if (SafeRead(begin + i * off::kBattleActorEntryStride, &actor) && actor) ++place;
    }
    return place;
}

bool BattleIsLive() { return g_battle_live; }

void OnPeerHallwayMove(const HallwayMoveMsg& m) {
    if (CurrentRole() != Role::Guest || g_hallway_queued >= 8) return;
    g_hallway_queue[g_hallway_queued++] = m;
}

unsigned long LastHallwayMoveTick() { return g_last_hallway_tick; }

bool HallwayMovesPending() { return g_hallway_queued > 0; }

bool BattleAtDecision() {
    const int s = OwnBattleState();
    return s > 0 && (s == g_state_select_skill || s == g_state_select_targets);
}

// "At a skill or target choice" is not enough: a monster the game plays passes
// through both choices in a frame or two and then acts, and a decision already in
// hand for another player's unit does the same. The save sent while such a turn
// was on its way was one action older than the fight the host then stood in
// (2026-10-10: two reloads out of three came back a turn behind for this reason).
bool BattleStandsStill() {
    if (!g_battle_live) return true;
    if (g_turn_held || g_blocked_on) return true;
    const uintptr_t battle = CurrentBattle();
    int state = 0;
    if (!battle || !SafeRead(battle + off::kBattle_State, &state)) return false;
    if (state != g_state_select_skill && state != g_state_select_targets) return false;
    const ActorSlot* cur = g_controllers.count() > 0 ? g_controllers.Current(battle) : nullptr;
    if (!cur) return false;
    // One of the engine's selectors has been asked for this turn (the game's own
    // AI, or a decision that was already in hand): it is on its way.
    if (g_selector_guid == cur->guid && g_selector_clock == g_doattack_calls) return false;
    // So is a turn whose answer from another player has been taken.
    if (RemoteDecisionTaken(cur->guid)) return false;
    // What is left waits for an answer nothing can give while the hold lasts: a
    // click (input is held, and so is the test AI), or another player's decision
    // (ParkTurnSkill and the turn gate leave it where it is). Without a hold --
    // the host pressed F10 to play on -- a choice is still the best moment there is.
    return true;
}

const char* BattleStallText() { return g_stall_text; }

// IS THE TURN THIS MACHINE WAITS FOR EVER GOING TO ARRIVE?
//
// Answered from what the two machines REPORT, the moment the reports prove it --
// never from how long the wait has been (the players' rule, 2026-10-09: this is a
// strategy game, a decision may take minutes, and a clock cannot tell a player
// who is thinking from a fight that is stuck). The old checks waited 20 s for
// "the other player is behind" and 30 s for "the fights have parted".
//
// This machine is waiting for another player's decision for `guid` at action
// count N with none in hand. The machine that decision must come from -- on the
// host the guest who commands the unit, on a guest the host, which relays every
// other guest's decisions -- last reported (net.h GameStateMsg):
//
//   busy                         it is still getting there: wait
//   deciding or waiting, at a different action count or on a different unit
//                                the two fights disagree about whose turn it is
//   waiting, same count and unit (host only: its owner waits for US)
//                                the two disagree about who commands it
//   no longer in the fight (after being in it during this wait)
//                                its fight ended without this turn
//
// and only when NOTHING IS ON ITS WAY either way (NetLinkQuiet: its report has
// counted everything sent to it, and everything it sent has arrived). Without
// that a report is a moment, not a fact: a pass decided there and still in flight
// looks exactly like "it is on another unit's turn".
//
// One automatic repair per stuck turn: the host sends that player the fight as it
// stands (the guest asks the host for it). If the same turn is proven stuck again
// after that, the players are told and FIX DESYNC is theirs to press -- reloading
// in a loop would be worse than saying so.
// The other game is on `wire` (host numbering) at our action count: a monster that
// has nothing it can use here passes there too, with no decision sent -- that game is
// a frame from moving on, not stuck (Cove regression 2026-12-07, coMN: the guest had
// passed the Grouper and judged the host's one-frame "waiting" on it a stall).
static bool PeerUnitPassesByItself(uint32_t wire) {
    const ActorSlot* s = g_controllers.count() > 0 ? g_controllers.ByGuid(FromWireGuid(wire))
                                                   : nullptr;
    return s && !s->is_hero && !MonsterHasUsableSkill(CurrentBattle(), s->actor);
}

void CheckRemoteWait(unsigned guid) {
    static unsigned w_guid = 0;
    static unsigned long w_clock = ~0ul;
    static bool w_saw_in_battle = false;
    static int w_repairs = 0;
    static bool w_reported = false;
    static bool w_was_held = false;
    static unsigned long w_asked_gen = 0;    // asked for the fight in this one (0: not)

    const ActorSlot* slot = (g_controllers.count() > 0) ? g_controllers.ByGuid(guid) : nullptr;
    if (!slot || slot->controller != Controller::Remote) return;
    // A MONSTER WITH NOTHING IT CAN USE IS NOBODY'S DECISION. The engine's
    // brain passes it on every machine (player_monster.cpp) and no player sends
    // anything. The game that got there first had already passed it and was on the
    // next unit at the SAME action count, and the host -- a frame before its own
    // brain was asked -- read that as "the fights disagree" and reloaded a guest
    // (Cove run 7, coPQ: Espec dead, the rank-3 Grouper with no target).
    if (!slot->is_hero && !MonsterHasUsableSkill(CurrentBattle(), slot->actor)) return;
    if (w_guid != guid || w_clock != g_doattack_calls) {
        w_guid = guid;
        w_clock = g_doattack_calls;
        w_saw_in_battle = false;
        w_repairs = 0;
        w_reported = false;
        w_was_held = false;
        w_asked_gen = 0;
        g_stall_text[0] = 0;
    }
    // ASKED, AND THE FIGHT HAS NOT BEEN REPLACED YET: the host's
    // barrier can let go for a moment before this game starts unloading, and the
    // same, unreloaded fight was then judged "one reload did not cure it" a second
    // after asking. Judge again only in the fight the reload brings.
    if (w_asked_gen && w_asked_gen == g_battle_gen) return;
    // A player is loading (a repair under way, a newcomer): its reports are of a
    // game on its way here. Once that is over the question may be asked again.
    if (BarrierHolding()) {
        w_was_held = true;
        return;
    }
    if (w_was_held) {
        w_was_held = false;
        w_reported = false;
        w_saw_in_battle = false;
    }
    if (w_reported) return;
    if (CurrentRole() == Role::Guest && !g_clock_adopted) return;
    if (RemoteDecisionInHand(guid)) return;
    // The host left this fight by retreating, and that retreat is already here,
    // to be played this frame: nothing is stuck. NOT inside the turn gate
    // (g_blocked_on): the frame is held there and the retreat can only be played
    // between frames, so the fight is sent again instead -- the host's save after
    // its retreat, the state it is in.
    if (HostRetreatPending() && g_blocked_on == 0) return;

    const bool host = CurrentRole() == Role::Host;
    GameStateMsg r{};
    uint8_t owner = kNetAllPlayers;
    if (!SeatGameState(*slot, &r, &owner)) return;
    if (host && owner >= kMaxPlayers) return;
    if (r.in_battle) w_saw_in_battle = true;
    if (!NetLinkQuiet(host ? owner : 0)) return;

    const unsigned wire = ToWireGuid(guid);
    const char* who = host ? PlayerName(owner) : "the host";
    char why[200] = {};
    if (!r.in_battle) {
        if (!w_saw_in_battle) return;          // not in the fight yet: it may be arriving
        sprintf_s(why, "%s's game is no longer in this fight", who);
    } else if (r.turn == kTurnBusy) {
        return;                                // getting there by itself
    } else if (r.decision_clock == g_doattack_calls && r.acting_guid != wire &&
               PeerUnitPassesByItself(r.acting_guid)) {
        return;                                // it is on a turn nobody decides: passing
    } else if (r.decision_clock != g_doattack_calls || r.acting_guid != wire) {
        // What that game said it was doing (2026-11-12: a host judged a guest "parted"
        // 1.8 s after sending it a move the guest had parked and was about to play;
        // the report must have said it was not busy, and the log could not say why).
        sprintf_s(why, "%s's fight is on unit %u at action %u (it says it is %s), this one on "
                  "unit %u at action %lu", who, r.acting_guid, r.decision_clock,
                  r.turn == kTurnDeciding ? "choosing" : "waiting for a move", wire,
                  g_doattack_calls);
    } else if (host && r.turn == kTurnWaiting) {
        sprintf_s(why, "%s is waiting for the host to decide for unit %u, and the host for %s",
                  who, wire, who);
    } else {
        return;                                // same turn, and its owner is deciding
    }

    w_reported = true;
    const char* name = slot->name[0] ? slot->name : "?";
    if (w_repairs > 0) {
        sprintf_s(g_stall_text, sizeof(g_stall_text),
                  "%s's turn is still out of step after reloading. Press FIX DESYNC.", name);
        Logf("STALL: %s's turn cannot arrive -- %s -- and one reload did not cure it; "
             "left to the players (FIX DESYNC)", name, why);
        return;
    }
    ++w_repairs;
    sprintf_s(g_stall_text, sizeof(g_stall_text),
              "The two games disagree about %s's turn -- sending the fight again.", name);
    Logf("STALL: %s's turn cannot arrive -- %s (nothing is on its way either way)", name, why);
    if (host) {
        ResyncNowFor(owner, "the two fights disagree on whose turn it is");
        return;
    }
    // The host sees the same thing from its side when it is waiting for a unit of
    // ours, and repairs it; otherwise it has to be asked.
    const ActorSlot* theirs = g_controllers.ByGuid(FromWireGuid(r.acting_guid));
    if (r.turn == kTurnWaiting && theirs && ActorSeat(*theirs) == MyPlayer()) {
        Logf("STALL: the host is waiting on a unit of this player's and will send the fight");
    } else {
        Logf("STALL: asking the host to send the fight again (FIX DESYNC)");
        w_asked_gen = g_battle_gen;
        SendResyncRequest(ResyncReason::FightStall);
    }
}

// A PLAYER THE HOST'S FIGHT NEVER REACHED. Guests are put into a fight by the tile the host stepped
// on (tile_fight.cpp). A fight that does not start from a tile -- a wandering boss such as the
// Collector, the Farmstead's waves -- does not reach them that way.
//
// Proven from the player's report, never from a clock: it is in the dungeon (state 8), following,
// NOT in a battle, nothing is on its way into it (GameStateMsg.arriving), and nothing is in flight
// either way (NetLinkQuiet: its report has counted every message sent to it, the tile fight
// included). Then it is sent the fight as it stands -- the same mid-fight road a stalled turn's
// repair takes (ResyncNowFor holds the fight still while it loads). Once per player per fight: a
// second miss is said, not looped on.
//
// NEVER A PLAYER WHO WAS IN IT. A guest whose own hero lands the last blow ends its fight first,
// and then stands in the dungeon, out of battle, with the link quiet, while the host's fight is
// still live. That looks like "never brought in" by every other test, so the rule also needs the
// player NOT SEEN in this fight.
void CheckPlayersInFight() {
    static uint8_t sent_mask = 0;
    static uint8_t seen_mask = 0;
    static uint32_t base[kMaxPlayers] = {};
    static unsigned long fight = ~0ul;
    if (CurrentRole() != Role::Host || !g_battle_live) return;
    if (fight != g_battle_start_clock) {
        fight = g_battle_start_clock;
        sent_mask = 0;
        seen_mask = 0;
        for (uint8_t q = 1; q < kMaxPlayers; ++q) base[q] = NetBattleReports(q);
    }
    if (BarrierHolding()) return;
    for (uint8_t p = 1; p < kMaxPlayers; ++p) {
        if (!NetPlayerConnected(p)) continue;
        GameStateMsg r{};
        if (!PlayerGameState(p, &r)) continue;
        const uint8_t bit = static_cast<uint8_t>(1u << p);
        if (r.in_battle || NetBattleReports(p) != base[p]) seen_mask |= bit;
        if (seen_mask & bit) continue;
        if (r.in_battle || !r.following || r.state != 8 || r.arriving) continue;
        if (!NetLinkQuiet(p)) continue;
        if (sent_mask & bit) continue;
        sent_mask |= bit;
        Logf("fight: %s's game was never brought into this fight (it is in the dungeon "
             "with no fight on its way, and nothing is in flight) -- sending it the fight",
             PlayerName(p));
        ResyncNowFor(p, "this fight never reached that player");
    }
}

// Every frame while a turn is being decided (the gate calls CheckRemoteWait
// itself while it blocks).
void WatchForStall(int state, const ActorSlot* cur) {
    const bool deciding = (state == g_state_select_skill || state == g_state_select_targets);
    if (!deciding || !cur || cur->controller != Controller::Remote) {
        if (g_stall_text[0]) g_stall_text[0] = 0;
        return;
    }
    CheckRemoteWait(cur->guid);
}

void OnPeerBattleSurprise(int surprise) {
    if (CurrentRole() != Role::Guest || surprise < 0 || surprise > 2) return;
    g_host_surprise = surprise;
    g_host_surprise_seen_fight = false;
    Logf("surprise: the host says %s", SurpriseName(surprise));
}

int OwnBattleState() {
    const uintptr_t b = CurrentBattle();
    int s = 0;
    if (!b || !SafeRead(b + off::kBattle_State, &s)) return 0;
    return s;
}

void RebuildBattleControllers() {
    const uintptr_t battle = CurrentBattle();
    if (!battle || !g_rtti || !BattleIsLive()) return;
    // The engine may have ended the fight since the last poll: there is nothing
    // to build a table from then, and an empty one must not replace the last.
    int state = 0;
    if (!SafeRead(battle + off::kBattle_State, &state) || state <= 0 ||
        state >= off::kBattleStateCount) {
        return;
    }
    if (g_controllers.Build(battle, *g_rtti)) {
        GuidMapObserveLocal(g_controllers);
        GuidMapSendIfHost(g_controllers);
    }
}

const ControllerTable& BattleControllers() { return g_controllers; }

} // namespace ddc
