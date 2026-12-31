// action.cpp -- the guest's monster decisions, applied on the host.

#include "action.h"
#include "brain_cooldowns.h"
#include "ini_gate.h"

#include <windows.h>
#include <cstring>

#include "log.h"
#include "monster_control.h"
#include "window_label.h"
#include "net.h"
#include "rng_probe.h"
#include "battle_probe.h"
#include "guid_map.h"
#include "join.h"
#include "item_sync.h"
#include "resync.h"
#include "controller.h"
#include "game_state.h"
#include "seats.h"
#include "sync_barrier.h"

namespace ddc {
namespace {

// Guest: the half-formed decision, between the skill hook and the target hook.
bool      g_staged = false;
ActionMsg g_stage{};

// Host: at most one action per actor. A monster acts once per turn and the
// wire is ordered by the turn itself, so a single slot per guid is enough --
// a second action for the same actor before the first is consumed means the
// guest got ahead, which is a turn-gating bug and worth seeing in the log.
constexpr int kMaxPending = 16;
struct Pending {
    ActionMsg msg;
    bool      live;
};
Pending g_pending[kMaxPending] = {};

// Armed by TakeRemoteSkill for the selector call that immediately follows it.
bool    g_target_armed = false;
uint8_t g_armed_target = 0;

uint32_t g_armed_guids[kMaxTargets] = {};
int      g_armed_guid_count = 0;
uint8_t  g_armed_kind = 0;
int32_t  g_armed_cd_keys[kMaxCooldowns] = {};
int32_t  g_armed_cd_vals[kMaxCooldowns] = {};
int      g_armed_cd_count = 0;
uint32_t g_armed_cd_guid = 0;
int32_t  g_taken_rng = 0;
int32_t  g_taken_rules = 0;
uint32_t g_expected_seq = 0;

unsigned long g_gate_timeouts = 0;

// The decision TakeRemoteSkill last handed out and the action count it was for
// (see RemoteDecisionInHand).
uint32_t g_taken_guid = 0;
unsigned long g_taken_clock = 0;

} // namespace

void StageLocalSkill(uint32_t actor_guid, int32_t skill_id, ActionKind kind) {
    if (CurrentRole() != Role::Guest) return;
    g_staged = true;
    g_stage = ActionMsg{};
    g_stage.kind = static_cast<uint8_t>(kind);
    g_stage.actor_guid = actor_guid;
    g_stage.skill_id = skill_id;
    g_stage.target_rank = kNoTarget;
}

void StageLocalTargets(const uint32_t* guids, int count) {
    if (CurrentRole() != Role::Guest || !g_staged || !guids) return;
    if (count > kMaxTargets) count = kMaxTargets;
    for (int i = 0; i < count; ++i) g_stage.targets[i] = guids[i];
    g_stage.target_count = static_cast<uint8_t>(count > 0 ? count : 0);
}

bool HasStagedAction() { return g_staged; }

void SendStagedAction(uint8_t target_rank) {
    if (CurrentRole() != Role::Guest || !g_staged) return;
    g_staged = false;
    if (g_stage.actor_guid == 0) {
        // No guid means the vtable call failed; sending it would make the host
        // match against 0 and apply the action to the wrong actor.
        Logf("action: NOT sending -- staged actor had no guid");
        return;
    }
    g_stage.target_rank = target_rank;
    g_stage.rng_state = BattleStreamState();
    g_stage.rules_state = RulesStreamState();
    SendAction(g_stage);
}

// Keep the window alive while this thread is blocked.
//
// A long wait on the game's main thread stops the Windows message queue being
// drained, so the window stops repainting and Windows marks it "Not responding".
// That is not cosmetic here: an unresponsive window cannot reliably take focus,
// and monster control needs focus to read the player's keys -- so the wait
// actively prevented the thing it was waiting for.
//
// Pumping messages does NOT advance game logic. It repaints, handles focus, and
// lets SDL queue input the game will consume later through its own PollEvent.
void PumpMessages() {
    MSG msg;
    int guard = 0;
    while (guard++ < 64 && PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
}

bool PeekRemoteAction(uint32_t actor_guid, ActionMsg* out) {
    if (!actor_guid || !out) return false;
    for (int i = 0; i < kMaxPending; ++i) {
        if (!g_pending[i].live || FromWireGuid(g_pending[i].msg.actor_guid) != actor_guid) continue;
        *out = g_pending[i].msg;
        return true;
    }
    return false;
}

void SetExpectedSeq(uint32_t seq) { g_expected_seq = seq; }

void SendDecision(uint32_t actor_guid, int32_t skill_id, ActionKind kind,
                  const uint32_t* target_guids, int target_count,
                  uint8_t target_rank, uint32_t seq, int8_t move_ranks, uintptr_t actor) {
    if (CurrentRole() == Role::None || actor_guid == 0) return;

    ActionMsg a{};
    a.kind = static_cast<uint8_t>(kind);
    a.move_ranks = move_ranks;
    a.actor_guid = actor_guid;
    a.skill_id = skill_id;
    a.target_rank = target_rank;    // still the only reference that works for a corpse
    a.rng_state = BattleStreamState();
    a.rules_state = RulesStreamState();
    a.seq = seq;
    if (actor) {
        const int n = ReadBrainCooldowns(actor, a.cd_keys, a.cd_vals, kMaxCooldowns);
        a.cd_count = static_cast<uint8_t>(n > 0 ? n : 0);
    }
    if (target_guids && target_count > 0) {
        if (target_count > kMaxTargets) target_count = kMaxTargets;
        for (int i = 0; i < target_count; ++i) a.targets[i] = target_guids[i];
        a.target_count = static_cast<uint8_t>(target_count);
    }
    SendAction(a);
}

void OnRemoteAction(const ActionMsg& a) {
    // Both roles now receive: monster decisions land on the host, hero decisions
    // land on the guest. The pending table is shared -- the guids never collide,
    // because a hero is 1..4 and a monster is 20+.
    if (CurrentRole() == Role::None) return;

    // DEVELOPER TEST ONLY ([diag] test_drop_action=N, a guest): lose the Nth
    // decision that arrives, so a turn that can never be answered exists on demand
    // and the stall check (battle_probe.cpp CheckRemoteWait) is seen working.
    if (CurrentRole() == Role::Guest) {
        static int drop_at = -1;
        static int seen = 0;
        if (drop_at < 0) {
            char ini[MAX_PATH] = {};
            GetModuleFileNameA(nullptr, ini, sizeof(ini));
            char* slash = strrchr(ini, '\\');
            if (slash) slash[1] = 0;
            strcat_s(ini, "ddcoop.ini");
            drop_at = static_cast<int>(DdcIniInt("diag", "test_drop_action", 0, ini));
        }
        if (drop_at > 0 && ++seen == drop_at) {
            Logf("action: DEVELOPER TEST -- losing decision #%d (guid=%u, seq %u) on purpose",
                 seen, a.actor_guid, a.seq);
            return;
        }
    }

    int free_slot = -1;
    for (int i = 0; i < kMaxPending; ++i) {
        if (g_pending[i].live && g_pending[i].msg.actor_guid == a.actor_guid) {
            Logf("action: guid=%u already had an unconsumed action (skillId=%d) -- "
                 "the guest is ahead of us; overwriting",
                 a.actor_guid, g_pending[i].msg.skill_id);
            free_slot = i;
            break;
        }
        if (!g_pending[i].live && free_slot < 0) free_slot = i;
    }
    if (free_slot < 0) {
        Logf("action: pending table full, dropping action for guid=%u", a.actor_guid);
        return;
    }
    g_pending[free_slot] = Pending{a, true};
}

bool TakeRemoteSkill(uint32_t actor_guid, int32_t* skill_id) {
    if (CurrentRole() == Role::None || actor_guid == 0) return false;
    // Items the deciding player used this turn go first: there they were used
    // before the action was decided, and they arrive ahead of it on the connection.
    ItemSyncApplyInFight(actor_guid);
    // A target may be a summon raised this round, paired only once ours exists.
    GuidMapRefreshParty();
    for (int i = 0; i < kMaxPending; ++i) {
        if (!g_pending[i].live || FromWireGuid(g_pending[i].msg.actor_guid) != actor_guid) continue;

        // Sequence gate. An action from an earlier turn is stale -- applying it
        // replays a decision the battle has moved past. One from a later turn is
        // not ours yet; leave it pending.
        const uint32_t seq = g_pending[i].msg.seq;
        if (g_expected_seq && seq && seq != g_expected_seq) {
            if (seq < g_expected_seq) {
                Logf("action: DROPPING stale action for guid=%u (seq %u, we are on %u)",
                     actor_guid, seq, g_expected_seq);
                g_pending[i].live = false;
            }
            continue;
        }

        *skill_id = g_pending[i].msg.skill_id;
        g_armed_target = g_pending[i].msg.target_rank;
        g_target_armed = true;

        g_taken_rng = g_pending[i].msg.rng_state;
        g_taken_rules = g_pending[i].msg.rules_state;
        g_armed_kind = g_pending[i].msg.kind;
        g_armed_guid_count = g_pending[i].msg.target_count;
        if (g_armed_guid_count > kMaxTargets) g_armed_guid_count = kMaxTargets;
        for (int k = 0; k < g_armed_guid_count; ++k) {
            g_armed_guids[k] = FromWireGuid(g_pending[i].msg.targets[k]);
        }
        g_armed_cd_count = g_pending[i].msg.cd_count;
        if (g_armed_cd_count > kMaxCooldowns) g_armed_cd_count = kMaxCooldowns;
        for (int k = 0; k < g_armed_cd_count; ++k) {
            g_armed_cd_keys[k] = g_pending[i].msg.cd_keys[k];
            g_armed_cd_vals[k] = g_pending[i].msg.cd_vals[k];
        }
        g_armed_cd_guid = actor_guid;
        g_pending[i].live = false;
        g_taken_guid = actor_guid;
        g_taken_clock = DecisionClock();
        return true;
    }
    return false;
}

int TakeRemoteCooldowns(uint32_t* actor_guid, int32_t* keys, int32_t* vals, int max) {
    const int n = g_armed_cd_count < max ? g_armed_cd_count : max;
    for (int k = 0; k < n; ++k) { keys[k] = g_armed_cd_keys[k]; vals[k] = g_armed_cd_vals[k]; }
    if (actor_guid) *actor_guid = g_armed_cd_guid;
    g_armed_cd_count = 0;
    return n;
}

bool ArmedRemoteIsFriendly() {
    return g_target_armed && g_armed_kind == static_cast<uint8_t>(ActionKind::Friendly);
}

bool ArmedRemoteTargetsOnly(uint32_t actor_guid) {
    return g_target_armed && g_armed_guid_count == 1 && g_armed_guids[0] == actor_guid;
}

bool TakeRemoteTarget(uint8_t* target_rank) {
    if (!g_target_armed) return false;
    const uint8_t t = g_armed_target;
    g_target_armed = false;
    if (t == kNoTarget) return false;   // the remote skill targets nothing
    *target_rank = t;
    return true;
}

// The decision TakeRemoteSkill last handed out, and the action count it was for.
// Between taking a decision and executing it the turn still looks like "waiting
// with nothing in hand" -- the pending entry is gone, the engine has not acted --
// and a report made in that window read as a stuck turn to everyone else.
void ForgetRemoteActions() {
    int n = 0;
    for (int i = 0; i < kMaxPending; ++i) {
        if (g_pending[i].live) ++n;
        g_pending[i].live = false;
    }
    g_taken_guid = 0;
    g_target_armed = false;
    g_armed_guid_count = 0;
    g_armed_cd_count = 0;
    if (n) Logf("action: %d decision(s) for the fight that just ended were never used -- dropped", n);
}

void ResendPendingDecisions(uint8_t players) {
    if (CurrentRole() != Role::Host || !players) return;
    int n = 0;
    const uint8_t old_mask = NetSetSendMask(players);
    for (int i = 0; i < kMaxPending; ++i) {
        if (!g_pending[i].live) continue;
        SendAction(g_pending[i].msg);
        ++n;
    }
    NetSetSendMask(old_mask);
    if (n) {
        Logf("action: %d decision(s) not played yet were sent again to the player(s) who "
             "were loading", n);
    }
}

bool RemoteDecisionInHand(uint32_t actor_guid) {
    if (!actor_guid) return false;
    if (HasUsableRemoteAction(actor_guid, static_cast<uint32_t>(DecisionClock() + 1))) return true;
    return g_taken_guid == actor_guid && g_taken_clock == DecisionClock();
}

bool RemoteDecisionTaken(uint32_t actor_guid) {
    return actor_guid && g_taken_guid == actor_guid && g_taken_clock == DecisionClock();
}

void NoteActingUnit(uint32_t actor_guid) {
    // The turn has moved to another unit: whatever was taken has been played. (A
    // pass does not advance the action count, so the count alone cannot say.)
    if (g_taken_guid && actor_guid != g_taken_guid) g_taken_guid = 0;
}

bool HasUsableRemoteAction(uint32_t actor_guid, uint32_t expected_seq) {
    if (!actor_guid) return false;
    for (int i = 0; i < kMaxPending; ++i) {
        if (!g_pending[i].live || FromWireGuid(g_pending[i].msg.actor_guid) != actor_guid) continue;
        const uint32_t seq = g_pending[i].msg.seq;
        if (!expected_seq || !seq || seq == expected_seq) return true;
    }
    return false;
}

bool WaitForRemoteAction(uint32_t actor_guid) {
    // BOTH roles wait. The gate was host-only, which made it half a mechanism:
    // the host blocked for monster decisions, but nothing made the guest block
    // for hero ones. A live run showed the consequence starkly -- the guest's
    // autobattle finished the ENTIRE fight while the host's player was on turn
    // five, and every hero decision arrived at a battle that was already over.
    //
    // A turn cannot proceed without the decision that defines it, whichever side
    // owns it.
    //
    // NO CLOCK IN HERE (the players' rule, 2026-10-09: this is a strategy game and
    // a decision may take minutes). The wait ends on one of three EVENTS: the
    // decision arrives; the connection it could have come over is gone; or the
    // owner's own report proves it will never send one (CheckRemoteWait), which
    // sends the fight again and still waits. It used to give up after 120 s with
    // no peer, and to judge a fight "stuck" after 20 s and "parted" after 30 s.
    if (CurrentRole() == Role::None || actor_guid == 0) return false;

    // Already here? Then the guest was ahead and there is nothing to wait for --
    // unless the game is standing still for a player who is loading: no turn is
    // played then, decided or not (the wait below ends with the hold).
    if (HasUsableRemoteAction(actor_guid, g_expected_seq) && !BarrierHolding()) return true;
    // ALREADY TAKEN FOR THIS TURN (2026-11-12, run7): the move was parked a moment
    // ago and the engine asked a selector anyway (an afflicted hero acting out).
    // It is no longer in the queue, so the loop below waited for a move this game
    // already had -- reporting "waiting", which the host read as a split fight --
    // and never left.
    if (RemoteDecisionTaken(actor_guid) && !BarrierHolding()) return true;
    if (RejoinPending()) return false;   // this game is about to reload: let the frame run

    // While this blocks, the frame's own state report does not run: say so here,
    // or every other machine sees this one as "busy" for as long as it waits.
    struct Blocked {
        explicit Blocked(uint32_t guid) { SetBlockedOnRemote(guid); PollGameState(); }
        ~Blocked() { SetBlockedOnRemote(0); }
    } blocked(actor_guid);

    const DWORD start = GetTickCount();
    bool seen = false;
    for (;;) {
        NetPoll();
        // THE GAME IS STANDING STILL FOR A PLAYER WHO IS LOADING: this turn is not
        // played, whether its decision has come or not, and it is not handed to
        // this machine because its owner's connection blinked -- a reloading
        // player drops and returns. On 2026-10-10 the save went out and the host
        // then played a turn whose decision was already in hand; the returning
        // player loaded a fight one turn older than the host's.
        // TOLD TO RELOAD WHILE WAITING HERE: the reload starts from the frame
        // (join.cpp PollJoin), which does not run while this blocks -- and the host
        // holds its barrier until THIS game has reloaded. Leave, and let the frame
        // take the game to the menu (run7: a guest sat here for good).
        if (RejoinPending()) {
            Logf("gate: this game is reloading the host's fight -- stopping the wait for "
                 "guid=%u so the reload can start", actor_guid);
            return false;
        }
        if (BarrierHolding()) {
            PollGameState();
            PollResync();
            BarrierPumpBlocked();
            PumpMessages();
            PumpOverlayFrame();
            Sleep(1);
            continue;
        }
        if (HasUsableRemoteAction(actor_guid, g_expected_seq) ||
            RemoteDecisionTaken(actor_guid)) {
            const DWORD waited = GetTickCount() - start;
            if (waited > 50) Logf("gate: waited %lums for guid=%u", waited, actor_guid);
            return true;
        }
        // WHOSE decision this is, not merely whether somebody is connected: with
        // three guests, one of them leaving used to end the wait for another's
        // unit. Only the owner's own connection going ends it. An owner that left
        // and came back is sent the fight (resync.cpp) and decides when it gets
        // to this turn.
        {
            const ControllerTable& table = BattleControllers();
            const ActorSlot* slot = table.count() > 0 ? table.ByGuid(actor_guid) : nullptr;
            if (!slot || !SeatConnected(*slot)) {
                Logf("gate: the player who commands guid=%u is no longer connected -- the "
                     "turn is decided here", actor_guid);
                return false;
            }
            // Waited for because it might be on its way into this fight -- and it is not.
            // (One that WAS in the fight is CheckRemoteWait's business below.)
            seen = seen || SeatInBattle(*slot);
            if (!seen && !SeatMayAnswer(*slot)) {
                Logf("gate: the player who commands guid=%u is not coming into this fight -- "
                     "the turn is decided here", actor_guid);
                return false;
            }
        }
        // Tell the others what this machine is waiting on, hear what they are
        // doing, and act the moment their reports prove this turn cannot arrive.
        PollGameState();
        CheckRemoteWait(actor_guid);
        PollResync();
        PumpMessages();
        // The player can answer their OWN monsters while this waits for the
        // other player's hero decision. Without this, pre-selection only
        // worked in the rare stretches when the guest was not blocked --
        // which is most of a battle.
        MonsterControlPollInput();
        PumpOverlayFrame();
        Sleep(1);   // yields without spinning the core; the wire is milliseconds
    }
}

int32_t TakeRngCorrection(int32_t* rules_state) {
    const int32_t v = g_taken_rng;
    if (rules_state) *rules_state = g_taken_rules;
    g_taken_rng = 0;                 // one correction per decision
    g_taken_rules = 0;
    return v;
}

int TakeRemoteTargetGuids(uint32_t* out, int max) {
    if (!out || g_armed_guid_count <= 0) return 0;
    const int n = (g_armed_guid_count < max) ? g_armed_guid_count : max;
    for (int i = 0; i < n; ++i) out[i] = g_armed_guids[i];
    g_armed_guid_count = 0;      // one use per decision
    return n;
}

unsigned long GateTimeouts() { return g_gate_timeouts; }

} // namespace ddc
