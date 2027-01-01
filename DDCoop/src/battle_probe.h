#pragma once
#include <cstdint>

namespace ddc {

class Resolver;
class RttiIndex;

// Hooks Battle::GetMonsterAISelectSkill (read-only) and logs, for every monster
// turn: the Battle instance, the acting actor, its skill list, and the state of
// the two fields that make up the monster-control injection seam
// (Battle+0x1EB and Actor+0x8E0). Verifies dd_offsets.h against reality.
// gate_ms: how long the host waits for the guest's decision on a monster
// turn. 0 disables the gate, which lets the host act on stale or absent
// actions -- useful for observing, never for a real session.
bool InstallBattleProbe(const Resolver& res, const RttiIndex& rtti, int force_skill_index,
                        int force_target_index, int gate_ms, bool hero_substitute,
                        bool nonblocking);

// Most recent Battle instance seen, or 0.
uintptr_t LastBattle();

// The shared decision clock -- one tick per executed action, identical on both
// machines. Used as a turn's identity: the same actor acting twice has two
// different clock values, which is what distinguishes "already answered this
// turn" from "still holding last turn's answer".
unsigned long DecisionClock();

// The clock when the current battle began, and the guest's note that the fight
// it is about to load was already under way on the host (so it must take the
// host's CURRENT count rather than the count the battle started at).
unsigned long BattleStartClock();

// The engine's own test, over every skill of a monster: can it do anything now?
bool MonsterHasUsableSkill(uintptr_t battle, uintptr_t actor);

// The guid of the actor whose turn is being decided, 0 when none.
unsigned CurrentActingGuid();
void NoteJoiningFightInProgress(int fight_turn);
// Host: the place in the turn order (living units only) of the last turn the
// save on disk has finished -- what a game loading that save must be on.
int BattleSavedTurnPlace();
// A place in the turn order counted over living units only. The live order keeps a dead unit's place until the
// round ends, a loaded fight never had it: this is the same number on both.
unsigned BattleLivingPlace(unsigned turn_index);
// The skill of a hero with this id, at the hero's own level.
uintptr_t HeroSkillById(uintptr_t actor, int32_t skill_id);

// Is a fight running right now? The Battle object is an inline sub-object of a
// holder that always exists, so its address proves nothing -- only its state
// field does, and the frame poll already reads that.
bool BattleIsLive();

// Host -> guest: a hero dragged to another rank outside a fight. The guest runs
// Actor_MoveSkill on its own copy of the hero, on the game thread.
struct HallwayMoveMsg;
void OnPeerHallwayMove(const HallwayMoveMsg& m);
// GetTickCount() of the last hallway move applied here (0 = none): the party-order
// check waits for it to settle before calling a reorder a desync.
unsigned long LastHallwayMoveTick();
// Guest: a hallway move from the host has arrived and is not applied yet.
bool HallwayMovesPending();

// The fight is waiting on a skill or target choice. Every turn before it has
// finished, including the engine's own bs_save for it.
bool BattleAtDecision();
// The fight cannot move on by itself: a turn is waiting where it is (for a player
// who is loading, for another machine's decision, or for this machine's own
// player to click). Only then does the save on disk describe the fight as it
// stands -- and stay that way.
bool BattleStandsStill();

// This side's own battle state machine value (Battle+0x288): 0 = none,
// 1 = bs_create ... 4 = waiting for the screen transition, >= 5 running.
int OwnBattleState();

// The live Battle object, or 0.
uintptr_t CurrentBattle();

// This player's hero will pass its turn (hero_ai.h HeroHasNothingToDo): made from
// the frame poll in skill selection as the Pass button makes it, Actor_MoveSkill to
// the rank it stands in.
void WantPassTurn(uintptr_t actor);

// This game alone ends `guid`'s turn with the engine's own pass (Actor_MoveSkill to
// the rank it stands in), sending nothing: the host's game has already spent that
// turn another way (a failed retreat, retreat_probe.cpp). Only while the engine is
// choosing a skill or targets for that hero. False if it is not that turn.
bool PassTurnHereOnly(unsigned guid);

// The live controller table -- who is in this fight and what each one is.
class ControllerTable;
const ControllerTable& BattleControllers();
// Rebuild the controller table now (seats changed mid-fight; seats.cpp).
void RebuildBattleControllers();

// Reads the battle state each frame and logs transitions. Also verifies the
// predicted kBattle_State offset: an out-of-range value says the offset is
// wrong rather than silently printing nonsense.
void PollBattleState();
// Guest: the host's surprise outcome for the fight it just created (see
// BattleSurpriseMsg); written into our battle before its surprise check.
void OnPeerBattleSurprise(int surprise);

// A turn that has not moved for a while because it is waiting on the other
// player, in words. Empty when nothing is stuck. A freeze used to be silent:
// both games kept rendering while neither could act, and only the logs said so.
const char* BattleStallText();
// What this machine is doing about the current turn, for its state report
// (net.h kTurnBusy / kTurnDeciding / kTurnWaiting).
uint8_t CurrentTurnReport();
// The turn gate is blocked inside the engine waiting for this unit's decision
// from another player (0 = no longer).
void SetBlockedOnRemote(unsigned guid);
// This machine waits for another player's decision for `guid`: act if the
// reports prove it can never arrive (see battle_probe.cpp).
void CheckRemoteWait(unsigned guid);

// Whose decision the engine is waiting for right now.
//
// The input gate asks this before letting a click through. It answers
// NotDeciding outside the two states where the engine actually wants a
// decision (bs_turn_select_skill / bs_turn_select_targets), so the gate can
// never swallow input during a menu, a cutscene, the town, or a battle that
// has already resolved.
enum class TurnInput {
    NotDeciding,  // the engine is not asking anyone for anything
    Local,        // this player's actor -- let input through
    Remote,       // the other player's actor -- block
    Unknown,      // cannot tell; treated as Local, because a wrong guess that
                  // locks a player out of their own game is worse than one
                  // that lets a stray click through
};

TurnInput CurrentTurnInput();

// The target rank player 2 just chose, or -1. Consumed once by the target
// selector call that follows their skill choice.
int TakePlayerTargetRank(bool* ally = nullptr);   // ally: the rank is on the actor's own side

// The battle state right now, or -1 when there is no live battle.
//
// Only for logging: it lets the frame loop bracket the engine tick during
// the states around a death, which is where the guest dies with no
// catchable exception.
int CurrentBattleStateForLog();

} // namespace ddc
