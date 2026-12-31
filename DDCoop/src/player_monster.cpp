// player_monster.cpp -- let player 2's monsters take a turn the way heroes do.

#include "player_monster.h"
#include "ini_gate.h"

#include <windows.h>
#include <intrin.h>

#include "action.h"
#include "battle_probe.h"
#include "controller.h"
#include "dd_offsets.h"
#include "hero_ai.h"
#include "log.h"
#include "monster_control.h"
#include "net.h"
#include "sync_barrier.h"
#include "rtti.h"
#include "seats.h"

namespace ddc {
using namespace off;   // dd_offsets.h
namespace {

// vtable slot 4: "who controls me?". Hero returns this, Monster returns null.
constexpr int kActorVtbl_GetController = 4;

using ControllerFn = uintptr_t (*)(uintptr_t actor);

ControllerFn g_monster_original = nullptr;
void** g_monster_slot = nullptr;
ControllerFn g_hero_original = nullptr;
void** g_hero_slot = nullptr;
bool g_active = false;
const ControllerTable* g_table = nullptr;

// The exact return address of the state machine's controller question. See
// kSlot4_ControllerCallReturn -- this is what makes the change surgical.
uintptr_t g_decision_site = 0;

// The autobattle flag, and whether we are currently holding it down.
//
// Inside the player branch the engine asks one more question before it agrees
// to wait:
//
//     140759b8c  CMP byte ptr [0x142a57d28],R12B
//     140759b93  JZ  0x140759bab      ; clear -> read Actor+0x8E0 and WAIT
//     140759ba1  CALL 0x14059dfc0     ; set   -> autobattle answers immediately
//
// The guest runs with -enable_autobattle because its HEROES need that selector
// (they are the other player's, and it is the only seam that can substitute
// their skills). So the flag is set, and a claimed monster turn would be
// answered instantly by autobattle rather than waited on -- the feature would
// look like it did nothing.
//
// It is cleared from inside the detour, 0x3B bytes and about fifteen
// instructions before the test that reads it, which is the one moment where
// there is no race with the frame loop. It is put back as soon as the acting
// actor is not one of ours, which is checked every frame.
unsigned char g_autobattle_saved = 0;
bool g_autobattle_held = false;

uintptr_t AutobattleFlagAddr() {
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    return base ? base + off::kGlobal_AutobattleFlag : 0;
}
unsigned long g_claimed = 0;      // times we answered "the player controls me"
unsigned long g_declined = 0;     // times we let the original answer stand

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

// "Has this turn been answered yet?"
//
// THE ENGINE DOES NOT CLEAR Actor+0x8E0 BETWEEN TURNS. On an actor's second
// turn the field still holds the skill from its first, and a non-zero parked
// skill is exactly what the waiting branch is looking for -- so the turn fired
// instantly, replaying the old decision against locally chosen targets, while
// the real one was still crossing the wire:
//
//     Dismas parked[0x8E0]=...5700 on entry (STALE -- engine did not clear it)
//     [do_skill] acting=Dismas  parked[0x8E0]=...5700 id=-256012680
//     net: ACTION seq=4 ... guid=2 ... targets=[21] rank=1     <- 13s too late
//
// So a claimed turn has its parked slot CLEARED before the engine reads it, and
// the clear happens here rather than in the frame loop because here there is no
// race: the read is fifteen instructions further on, in the same call.
//
// A turn's identity is (actor, decision clock). The clock ticks once per
// executed action on both machines, so the same actor acting twice has two
// different values -- which is what separates "already answered this turn" from
// "still holding last turn's answer".
uintptr_t g_answered_actor = 0;
unsigned long g_answered_clock = 0;
bool g_answered_valid = false;

void ClearParkedSkill(uintptr_t actor) {
    const uintptr_t slot = actor + off::kActor_ParkedSkill;
    if (IsBadWritePtr(reinterpret_cast<void*>(slot), sizeof(uintptr_t))) return;
    __try {
        *reinterpret_cast<volatile uintptr_t*>(slot) = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Is the answer for this actor already in hand?
//
// PeerInBattle() asks whether the other machine COULD still answer, and that is
// the right question only while the answer is still in the future. Once a
// decision has crossed the wire it is sitting in the queue, and whether the peer
// has since walked out of its battle says nothing about whether this turn can be
// played.
//
// Getting that wrong desynced a real fight. The two sides do not run in
// lockstep, and the guest lags: the host's battle ENDED at 22:30:49.744, and the
// guest did not reach its last hero's turn until 22:30:50.982. PeerInBattle()
// was false across that 1.2s gap, so the claim was declined, autobattle ran, and
// it overwrote the correct skill already parked from the wire --
//
//     host   DECISION #4 [ATTACK]   Reynauld  id=923934102
//     guest  DECISION #4 [FRIENDLY] Reynauld  id=-1991143885
//
// -- the only disagreement ever measured. The peer check still earns its keep
// for a turn nobody has answered (that is the freeze it was added to stop); it
// just must not discard an answer that has already arrived.
bool AnswerAlreadyWaiting(unsigned guid) {
    ActionMsg pending{};
    return PeekRemoteAction(static_cast<uint32_t>(guid), &pending);
}

// DEVELOPER TEST ONLY ([diag] auto_heroes=1): this side's heroes play
// themselves, so the fight harness can run a whole battle with nobody at either
// keyboard.
bool AutoHeroesDiag() {
    static int auto_heroes = -1;
    if (auto_heroes < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        auto_heroes = static_cast<int>(DdcIniInt("diag", "auto_heroes", 0, ini));
    }
    return auto_heroes > 0;
}

// A claimed turn is always one the OTHER side decides, and its targets must
// then be picked without a click -- so the flag goes back to ON afterwards,
// whatever it was. It may well have been OFF: this player's own hero just had
// the turn before (HeroControllerDetour).
void SetAutobattleFlag(unsigned char v) {
    const uintptr_t addr = AutobattleFlagAddr();
    unsigned char cur = 0;
    if (!addr || !SafeRead(addr, &cur) || cur == v ||
        IsBadWritePtr(reinterpret_cast<void*>(addr), 1)) return;
    DWORD old_prot = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(addr), 1, PAGE_READWRITE, &old_prot)) return;
    *reinterpret_cast<volatile unsigned char*>(addr) = v;
    VirtualProtect(reinterpret_cast<void*>(addr), 1, old_prot, &old_prot);
}

void HoldAutobattleDown() {
    if (!g_autobattle_held) {
        SetAutobattleFlag(0);
        g_autobattle_saved = 1;
        g_autobattle_held = true;
        return;
    }
    if (!g_autobattle_held) {
        const uintptr_t addr = AutobattleFlagAddr();
        unsigned char cur = 0;
        if (addr && SafeRead(addr, &cur) && cur != 0 &&
            !IsBadWritePtr(reinterpret_cast<void*>(addr), 1)) {
            DWORD old_prot = 0;
            if (VirtualProtect(reinterpret_cast<void*>(addr), 1, PAGE_READWRITE,
                               &old_prot)) {
                g_autobattle_saved = cur;
                *reinterpret_cast<volatile unsigned char*>(addr) = 0;
                VirtualProtect(reinterpret_cast<void*>(addr), 1, old_prot, &old_prot);
                g_autobattle_held = true;
            }
        }
    }
}

uintptr_t ControllerDetour(uintptr_t actor) {
    if (!g_active || !actor) {
        return g_monster_original ? g_monster_original(actor) : 0;
    }

    // SINGLE PLAYER MUST BE UNTOUCHED.
    //
    // Without DD_COOP_ROLE the transport is disabled and there is no partner at
    // all -- but the claim did not check for that. It handed a Brigand
    // Cutthroat's turn to "the player", the engine dutifully waited for a parked
    // skill, and nothing was ever going to park one: the game hung on a monster
    // turn in an ordinary solo session.
    //
    // The existing PeerInBattle() guard did not catch it because that only
    // covers actors marked Remote; with no role the controller table never marks
    // anything Remote, so the guard was never reached.
    //
    // A co-op mod that breaks the game when it is not doing co-op is worse than
    // one that does nothing, so this is the first question asked.
    if (CurrentRole() == Role::None) {
        static bool said = false;
        if (!said) {
            said = true;
            Logf("player-monster: no co-op role, so this is a single-player "
                 "session -- monster turns are left entirely to the AI");
        }
        ++g_declined;
        return g_monster_original ? g_monster_original(actor) : 0;
    }

    // ONE call site, and it is checked by exact address.
    //
    // This is the whole lesson of the first attempt. "Who controls you?" is not
    // a question about the UI -- the state machine asks it 19 times, and other
    // subsystems ask it too. Answering "the player" everywhere sent a monster
    // through hero-only quirk and buff bookkeeping and it died reading address
    // 0, three states before skill selection was even reached.
    //
    // The site that matters is the one whose answer chooses between calling the
    // AI and waiting for a parked skill. Every other caller gets exactly what
    // the game shipped, so nothing else in the engine can tell the difference.
    if (reinterpret_cast<uintptr_t>(_ReturnAddress()) != g_decision_site) {
        ++g_declined;
        return g_monster_original ? g_monster_original(actor) : 0;
    }

    // Not until the mod can actually SEE the battle.
    //
    // Claiming player control stops the AI selector being called, and that
    // selector used to be the only way the mod learned the battle pointer -- so
    // it went blind exactly when it took over. That is fixed at the source now
    // (CurrentBattle() reads the engine's own global), but the guard stays: if
    // there is no controller table there is nothing to park a skill with, and a
    // claimed turn with no answer behind it waits forever.
    if (!g_table || g_table->count() == 0) {
        return g_monster_original ? g_monster_original(actor) : 0;
    }

    // Any monster whose turn a PLAYER decides -- either player.
    //
    // This read "Controller::Local" while the feature was guest-only, and that
    // silently kept the host on the old path: on the host every monster is
    // Remote, so the claim was declined, the AI selector ran, and the host sat
    // in the blocking turn gate for six seconds with a stale frame. The claim
    // and the answer are separate questions. What matters here is only whether
    // a human decides this turn; WHICH human decides where the answer comes
    // from, and ParkMonsterSkill already handles both.
    //
    // A monster left to the AI is still declined, so co-op keeps its ordinary
    // monster turns.
    // THE GAME STANDS STILL FOR A PLAYER WHO IS LOADING -- AND KEEPS RUNNING.
    //
    // While the hold lasts, EVERY monster's turn is claimed the way a player's
    // monster is: the engine waits in skill selection for an answer, drawing and
    // animating as usual, and nothing gives it one (ParkTurnSkill leaves it be).
    // When the hold ends the claim is simply not made again and the turn goes to
    // whoever plays it. The first version of the hold stopped the turn INSIDE the
    // engine's selector instead (battle_probe.cpp HoldTurnWhileLoading), which
    // stops the whole game: the host's picture froze and flickered for the twenty
    // seconds three guests took to load (hand test 2026-10-10 15:18). That block
    // is still there for a turn this claim cannot hold; it should not be reached.
    if (BarrierHolding()) {
        static bool said = false;
        if (!said) {
            said = true;
            Logf("player-monster: a player is loading -- monster turns wait where they "
                 "are, and the game keeps running");
        }
        if (!TurnAnswered(actor)) ClearParkedSkill(actor);
        HoldAutobattleDown();
        ++g_claimed;
        return actor;
    }

    const ActorSlot* mine = g_table->ByActor(actor);
    if (!mine || mine->is_hero || mine->controller == Controller::AI) {
        return g_monster_original ? g_monster_original(actor) : 0;
    }

    // AUTO-BATTLE ON THE GUEST: its monsters are the game's to play, so the turn is
    // not claimed and the engine's own monster AI runs where it always runs. The
    // first version claimed the turn and called the brain from the frame poll
    // instead; the guest died inside target selection right after one of those,
    // with no exception to catch.
    //
    // THE SAME FOR ONE MONSTER THE GAME STILL HAS while a Monsters player exists:
    // a monster changes hands only after its own turn (seats.cpp HandOver), so
    // the one acting at the moment a Monsters player arrives stays the game's for
    // that turn. Asking only "does the game play the monsters" claimed it for a
    // player on the host, where nobody commands monsters: the fight stood still
    // on it (2026-10-10, Player 3 returning on the Madman's turn).
    if (mine->controller == Controller::Local &&
        (MonsterAutoBattle() || ActorSeat(*mine) == kGameSeat)) {
        ++g_declined;
        return g_monster_original ? g_monster_original(actor) : 0;
    }

    // DEVELOPER TEST ONLY ([diag] test_no_claim=1): this game's own monsters are
    // not claimed, as if the engine would not take the claim -- the road the "2
    // minute freeze" report took. Their turns reach the AI selector and are asked
    // there (battle_probe.cpp, WaitForPanelAnswer).
    if (mine->controller == Controller::Local) {
        static int no_claim = -1;
        if (no_claim < 0) {
            char ini[MAX_PATH] = {};
            GetModuleFileNameA(nullptr, ini, sizeof(ini));
            char* slash = strrchr(ini, '\\');
            if (slash) slash[1] = 0;
            strcat_s(ini, "ddcoop.ini");
            no_claim = static_cast<int>(DdcIniInt("diag", "test_no_claim", 0, ini));
            if (no_claim > 0) Logf("player-monster: DEVELOPER TEST -- this game's monsters are never claimed");
        }
        if (no_claim > 0) {
            ++g_declined;
            return g_monster_original ? g_monster_original(actor) : 0;
        }
    }

    // Nothing usable: not a decision for anyone, so neither player is asked and
    // neither machine waits -- the engine's brain passes it on both.
    if (!MonsterHasUsableSkill(CurrentBattle(), actor)) {
        static uintptr_t said_for = 0;
        if (said_for != actor) {
            said_for = actor;
            Logf("player-monster: %s has nothing it can use right now -- the game plays "
                 "this turn on both machines", mine->name[0] ? mine->name : "monster");
        }
        ++g_declined;
        return g_monster_original ? g_monster_original(actor) : 0;
    }

    // Never claim a turn nobody can answer.
    //
    // A claimed turn WAITS -- that is the whole point, and it is why the game no
    // longer freezes. But it waits forever if the decision cannot arrive, and
    // for a REMOTE actor the decision comes from a peer that has to be in the
    // same fight to produce one. It stalled a real session: the host's monsters
    // belong to the guest, and the guest was sitting at its title screen
    // watching, so every monster turn parked and the battle stopped.
    //
    // The peer's own state report answers this now. If it is not in a battle,
    // decline and let the AI play the turn -- a monster acting on its own is a
    // far better failure than a fight that cannot continue.
    // A PEER THAT IS LOADING IS NOT A PEER THAT IS ABSENT.
    //
    // The fallback below hands a turn to the AI when the other player cannot
    // answer -- right, when they are genuinely not there. But it fired while the
    // guest was merely RE-LOADING after a re-sync, and the AI played the guest's
    // monsters for it. In one run the battle began 25 seconds before the guest
    // finished loading, so the opening of the fight happened without it: exactly
    // the desync the player reported, with an enemy acting before the guest was
    // in.
    //
    // While the barrier holds we KNOW the guest is on its way, so the turn waits
    // instead. The distinction is between transient (loading, will answer) and
    // absent (no campaign, disconnected, sitting at a title screen) -- and the
    // barrier releases itself on timeout, so this cannot wait forever.
    if (mine->controller == Controller::Remote && BarrierHolding()) {
        static bool said = false;
        if (!said) {
            said = true;
            Logf("player-monster: the peer is mid-resync, so this turn WAITS for "
                 "it rather than letting the AI play the other player's monster");
        }
        if (!TurnAnswered(actor)) ClearParkedSkill(actor);
        HoldAutobattleDown();
        ++g_claimed;
        return actor;
    }

    // CONNECTED MEANS THE OTHER PLAYER DECIDES. FULL STOP.
    //
    // The AI is a fallback for having no partner, not for a partner who is slow.
    // Letting it act whenever the peer was not yet in the battle is what played
    // the guest's monsters during a re-sync and during the seconds after the
    // barrier released -- twice producing a fight whose opening the guest never
    // saw.
    //
    // So while a peer is CONNECTED, a monster it owns waits. Not connected, and
    // the AI plays as it always did, so single player and a dropped partner both
    // behave like an ordinary game.
    //
    // FOR AS LONG AS IT TAKES. There was a valve here that gave the turn to the AI
    // after 90 s -- which took a monster away from a player who was simply
    // thinking. A turn that can never be answered is recognised from the players'
    // reports instead (battle_probe.cpp CheckRemoteWait), and a player who has
    // left is no longer connected, which the condition below already asks.
    if (mine->controller == Controller::Remote && SeatConnected(*mine) &&
        !AnswerAlreadyWaiting(mine->guid)) {
        if (!TurnAnswered(actor)) ClearParkedSkill(actor);
        HoldAutobattleDown();
        ++g_claimed;
        return actor;
    }

    if (mine->controller == Controller::Remote && !SeatMayAnswer(*mine) &&
        !AnswerAlreadyWaiting(mine->guid)) {
        static bool said = false;
        if (!said) {
            said = true;
            Logf("player-monster: the peer is not in a battle, so its monsters "
                 "fall back to the AI rather than waiting for a decision that "
                 "cannot come");
        }
        return g_monster_original ? g_monster_original(actor) : 0;
    }

    // The engine tests further fields on whatever comes back. They are satisfied
    // for heroes; when they are not for a monster, the engine does NOT wait for the
    // player -- the turn goes to the game's own chooser, where it is asked about in
    // the panel with the game standing still (battle_probe.cpp, WaitForPanelAnswer).
    // Said once per monster in the player's log: a bug report then names which
    // monsters do this (2026-10-22, the "2 minute freeze" report came with no log).
    {
        unsigned char f12a0 = 0, f1296 = 0;
        int f1028 = 0, f102c = 0;
        SafeRead(actor + kActor_Field1310, &f12a0);
        SafeRead(actor + kActor_Field1306, &f1296);
        SafeRead(actor + kActor_ControlA, &f1028);
        SafeRead(actor + kActor_ControlB, &f102c);
        const bool passes = (f12a0 == 0) && ((f1028 == 0) || (f102c == 0) || (f1296 != 0));
        static unsigned said_guid[32] = {};
        static int said_n = 0;
        bool said = false;
        for (int i = 0; i < said_n; ++i) said = said || said_guid[i] == mine->guid;
        if (!passes && !said) {
            if (said_n < 32) said_guid[said_n++] = mine->guid;
            char nm[48] = {};
            ActorName(actor, nm, sizeof(nm));
            Logf("player-monster: the game will not let %s's turn wait with the game running "
                 "(+0x1310=%u +0x1098=%d +0x109C=%d +0x1306=%u) -- its turns are asked in the "
                 "panel with the picture standing still", nm[0] ? nm : "?", f12a0, f1028,
                 f102c, f1296);
        }
    }
    if (!TurnAnswered(actor)) ClearParkedSkill(actor);
    HoldAutobattleDown();
    ++g_claimed;
    return actor;                       // "I am my own controller", as a hero says
}

// A hero the OTHER player decides.
//
// Heroes already answer "the player controls me" -- their slot 4 returns this,
// which is why hero turns never froze. What freezes the GUEST is the next
// question: with -enable_autobattle set, the player branch hands the turn to the
// autobattle selector instead of waiting on a parked skill, and the mod's
// blocking wait for the host's decision lives inside that selector. So the guest
// sat frozen through every hero turn while the host played normally.
//
// This thunk changes nothing about the answer -- it returns exactly what the
// original returns. It only takes the one opportunity, at the one call site, to
// hold the autobattle flag down so the engine waits for a parked skill instead.
// ParkTurnSkill then fills it in from the wire, without blocking.
//
// Target selection DOES depend on the flag: the hold is released when skill
// selection ends, and only with autobattle set does the engine then pick the
// targets without a click. See EnsureGuestAutobattle.
uintptr_t HeroControllerDetour(uintptr_t actor) {
    const uintptr_t ret = reinterpret_cast<uintptr_t>(_ReturnAddress());
    const uintptr_t answer = g_hero_original ? g_hero_original(actor) : actor;
    if (!g_active || !actor || ret != g_decision_site) {
        ++g_declined;
        return answer;
    }
    // Same rule as the monster path: no role, no co-op, no interference.
    if (CurrentRole() == Role::None) {
        ++g_declined;
        return answer;
    }
    if (!g_table || g_table->count() == 0) return answer;

    const ActorSlot* who = g_table->ByActor(actor);

    // A player is loading (see ControllerDetour): this hero's turn waits in skill
    // selection like a turn waiting for a click -- the flag held down, so the
    // engine does not hand it to its own autobattle, where the wait would stop
    // the whole game. Input is held meanwhile, and so is the test AI.
    if (BarrierHolding() && who && who->is_hero) {
        if (who->controller == Controller::Remote && !TurnAnswered(actor)) ClearParkedSkill(actor);
        HoldAutobattleDown();
        ++g_claimed;
        return answer;
    }

    // NOTHING TO DO, and the engine's autobattle would skip the turn without a word
    // to the other machines (hero_ai.h HeroHasNothingToDo). Held like a person's
    // turn; the frame poll passes it (battle_probe WantPassTurn).
    if (who && who->is_hero && who->controller == Controller::Local && NetPeerConnected() &&
        (HeroAiEnabled() || AutoHeroesDiag()) && HeroHasNothingToDo(CurrentBattle(), actor)) {
        if (!TurnAnswered(actor)) ClearParkedSkill(actor);
        WantPassTurn(actor);
        HoldAutobattleDown();
        ++g_claimed;
        return answer;
    }

    // The developer hero AI wants out of this fight. Hold the autobattle flag
    // down for this one turn, so the engine waits in skill selection exactly as
    // it does for a person -- which is the moment the retreat button is pressed.
    // hero_ai.cpp does the retreat from the frame poll, or parks a skill if the
    // retreat does not take.
    if (who && who->is_hero && who->controller == Controller::Local && HeroAiEnabled() &&
        HeroAiWantsRetreat(actor)) {
        if (!TurnAnswered(actor)) ClearParkedSkill(actor);
        HoldAutobattleDown();
        ++g_claimed;
        return answer;
    }

    // THIS PLAYER'S OWN HERO. The autobattle flag is global and was ON for
    // whatever the other side decided last; left on, the engine would play this
    // hero by itself. Cleared here, at the one call site the engine asks from,
    // before it reads the flag. Not with the developer hero AI, which answers
    // at the autobattle seam and so needs it on.
    if (who && who->is_hero && who->controller == Controller::Local) {
        if (!HeroAiEnabled() && !AutoHeroesDiag()) SetAutobattleFlag(0);
        return answer;
    }

    if (!who || !who->is_hero || who->controller != Controller::Remote) return answer;

    // Same reasoning as for monsters: a hero the other player decides can only
    // wait if that player is in a position to decide -- OR has already decided.
    if (!SeatMayAnswer(*who) && !AnswerAlreadyWaiting(who->guid)) return answer;

    if (!TurnAnswered(actor)) ClearParkedSkill(actor);
    HoldAutobattleDown();
    ++g_claimed;
    return answer;
}

} // namespace

bool InstallPlayerControlledMonsters(const RttiIndex& rtti, int enabled) {
    if (!enabled) return false;

    // BOTH sides now, not just the guest.
    //
    // It was guest-only while this was the guest's feature: stop the guest
    // freezing while its player picks a monster's skill. But the host froze for
    // exactly as long, on the other end of the same wait -- sitting in the turn
    // gate with a stale frame, which is where the flicker came from too.
    //
    // The mechanism does not care where the answer comes from. A claimed turn
    // waits; the guest fills it from a keyboard and the host fills it from the
    // wire. Ownership is still decided by the controller table, so each side
    // only ever answers for what it commands.

    const VTable* vt = rtti.PrimaryVTable("Monster");
    if (!vt || !vt->table) {
        Logf("player-monster: no Monster vtable -- not installed");
        return false;
    }
    if (vt->slots.size() <= kActorVtbl_GetController) {
        Logf("player-monster: Monster vtable has only %zu slots", vt->slots.size());
        return false;
    }

    g_monster_slot = vt->table + kActorVtbl_GetController;
    DWORD old = 0;
    if (!VirtualProtect(g_monster_slot, sizeof(void*), PAGE_READWRITE, &old)) {
        Logf("player-monster: could not unprotect the vtable slot");
        return false;
    }
    g_monster_original = reinterpret_cast<ControllerFn>(*g_monster_slot);
    *g_monster_slot = reinterpret_cast<void*>(&ControllerDetour);
    VirtualProtect(g_monster_slot, sizeof(void*), old, &old);

    // The Hero vtable gets the same thunk, for a different reason.
    //
    // Heroes already answer "the player controls me", so nothing about the
    // ANSWER changes -- HeroControllerDetour returns exactly what the original
    // returns. It exists only to hold the autobattle flag down at that one call
    // site for a hero the other player decides, so the guest waits for a parked
    // skill instead of freezing inside the autobattle selector.
    //
    // Optional on purpose: if it cannot be installed, monsters still work and
    // the guest simply keeps its old hero-turn pause.
    const VTable* hvt = rtti.PrimaryVTable("Hero");
    if (hvt && hvt->table && hvt->slots.size() > kActorVtbl_GetController) {
        g_hero_slot = hvt->table + kActorVtbl_GetController;
        DWORD hold_prot = 0;
        if (VirtualProtect(g_hero_slot, sizeof(void*), PAGE_READWRITE, &hold_prot)) {
            g_hero_original = reinterpret_cast<ControllerFn>(*g_hero_slot);
            *g_hero_slot = reinterpret_cast<void*>(&HeroControllerDetour);
            VirtualProtect(g_hero_slot, sizeof(void*), hold_prot, &hold_prot);
            Logf("player-monster: Hero vtable[4] thunked too -- a hero the other "
                 "player decides will WAIT instead of running autobattle");
        } else {
            g_hero_slot = nullptr;
            Logf("player-monster: could not unprotect the Hero vtable slot -- "
                 "hero turns keep their old pause");
        }
    } else {
        Logf("player-monster: no usable Hero vtable -- hero turns keep their "
             "old pause");
    }

    g_decision_site = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) +
                      off::kSlot4_ControllerCallReturn;
    g_active = true;
    Logf("player-monster: the only call site that changes is %p (rva 0x%llX)",
         reinterpret_cast<void*>(g_decision_site),
         static_cast<unsigned long long>(off::kSlot4_ControllerCallReturn));
    Logf("player-monster ON  -- our monsters now answer vtable[4] like heroes, so "
         "the engine should WAIT on their turns instead of asking the AI");
    return true;
}

void SetPlayerMonsterTable(const ControllerTable* table) { g_table = table; }

bool PlayerControlledMonstersActive() { return g_active; }

void RestoreAutobattle() {
    if (!g_autobattle_held) return;
    const uintptr_t addr = AutobattleFlagAddr();
    if (!addr || IsBadWritePtr(reinterpret_cast<void*>(addr), 1)) {
        g_autobattle_held = false;
        return;
    }
    DWORD old_prot = 0;
    if (VirtualProtect(reinterpret_cast<void*>(addr), 1, PAGE_READWRITE, &old_prot)) {
        *reinterpret_cast<volatile unsigned char*>(addr) = g_autobattle_saved;
        VirtualProtect(reinterpret_cast<void*>(addr), 1, old_prot, &old_prot);
    }
    g_autobattle_held = false;
}

bool AutobattleHeld() { return g_autobattle_held; }

// THE GUEST NEEDS AUTOBATTLE ON, WHATEVER IT WAS STARTED WITH.
//
// The flag is Darkest+0x338 -- what "-enable_autobattle" sets. The launch
// scripts always passed that switch to the guest; a guest started from Steam
// does not. Without it a host hero's turn on the guest parks the host's skill
// correctly and then waits in bs_turn_select_targets for a CLICK: the hold above
// puts back whatever the flag was, and only with it set does the engine pick the
// targets itself (the host's are applied at execution anyway). Every host hero
// turn stalled until the 60 s input valve let the guest's player click a hero.
//
// So the guest sets it, and a process that stops being the guest (the panel
// switched it to host) gets it cleared again -- a host with autobattle on would
// have its own heroes played for it.
void EnsureGuestAutobattle() {
    if (g_autobattle_held) return;               // mid-claim: the hold owns it
    // The flag follows whose turn it is. OFF for this player's own hero (the
    // game waits for a click), ON for everything else -- the other players'
    // heroes and monsters, whose targets the engine picks while the wire's are
    // applied at execution. The hero detour sets it at the turn's start; this
    // keeps it right between turns. The hero AI answers at the autobattle seam,
    // so its heroes keep the flag ON too.
    //
    // Outside a fight it is what it always was: ON for a guest, OFF for the
    // host, so the host's own game never runs with autobattle set.
    const ActorSlot* cur_slot = (g_table && g_table->count() > 0 && BattleIsLive())
        ? g_table->Current(CurrentBattle()) : nullptr;
    unsigned char want = CurrentRole() == Role::Guest ? 1 : 0;
    if (cur_slot) {
        const bool own_hero = cur_slot->is_hero && cur_slot->controller == Controller::Local &&
                              !HeroAiEnabled() && !AutoHeroesDiag();
        want = own_hero ? 0 : 1;
    } else if (HeroAiEnabled() || AutoHeroesDiag()) {
        want = 1;
    }
    SetAutobattleFlag(want);
}

void NoteTurnAnswered(uintptr_t actor, unsigned long clock) {
    g_answered_actor = actor;
    g_answered_clock = clock;
    g_answered_valid = true;
}

bool TurnAnswered(uintptr_t actor) {
    return g_answered_valid && g_answered_actor == actor &&
           g_answered_clock == DecisionClock();
}

// True once this turn's stale value has been cleared, so the parking code knows
// a non-zero field is a real answer rather than last turn's leftovers.
bool TurnCleared(uintptr_t actor) { return TurnAnswered(actor); }

void LogPlayerMonsterCounters() {
    if (!g_active) return;
    Logf("player-monster: claimed=%lu declined=%lu -- declined are the callers "
         "left untouched", g_claimed, g_declined);
}

} // namespace ddc
