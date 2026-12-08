#pragma once
#include <cstdint>

#include "net.h"

namespace ddc {

// Monster decisions crossing the wire.
//
// DIRECTION: guest -> host. In the PvP shape this mod is being built toward,
// player 2 (the guest) commands the monsters, so the guest is where a monster
// decision originates and the host is where it must be reproduced. The two
// injection seams it lands on are already proven -- battle_probe returns a
// skill pointer, target_probe rewrites the selector's chosen rank -- so this
// layer only has to decide WHAT they inject, never HOW.
//
// A decision is (guid, skill index, target rank). All three mean the same thing
// in both processes: the guid comes from Actor vtable slot 5 and was verified
// identical across two live instances, the skill index is a position in the
// actor's own skill array, and the target rank is 0-based within the target
// party. Nothing here is a pointer or an initiative-array position -- the actor
// array is re-sorted every round, so a position would be meaningless remotely.
//
// The decision is assembled in two steps because the engine makes it in two
// steps: the monster brain picks a skill first, then the selector picks a
// target. The guest stages the skill, then completes and sends when the target
// is known.

// A skill that takes no target still has to cross the wire. Nine of fourteen
// monster turns in the first live test produced an EMPTY target vector --
// correct engine behaviour for self-buffs and untargeted skills -- and the
// first version of this layer dropped every one of them, because it only sent
// when the selector returned something. So "no target" is a value, not an
// absence.
constexpr uint8_t kNoTarget = 0xFF;

// --- guest side -----------------------------------------------------------
// Staged when the brain picks a skill, completed and sent when the target is
// known -- because the engine makes the decision in those two steps.
void StageLocalSkill(uint32_t actor_guid, int32_t skill_id, ActionKind kind);
void SendStagedAction(uint8_t target_rank);

// Targets discovered at execution time (Actor_Do*Skill), as guids. Merged into
// whatever is staged before it is sent.
void StageLocalTargets(const uint32_t* guids, int count);

// True while a decision is staged but not yet sent -- i.e. the monster brain
// has chosen but the selector has not run. Lets the target seam tell "the
// selector returned nothing" apart from "there was nothing to send".
bool HasStagedAction();

// --- host side ------------------------------------------------------------
void OnRemoteAction(const ActionMsg& a);

// Consume the remote skill for this actor, if one arrived. Arms the matching
// target rank for the selector call that always follows.
bool TakeRemoteSkill(uint32_t actor_guid, int32_t* skill_id);

// The sender's RNG state for the action just consumed, taken ONCE.
//
// Deliberately consumed at EXECUTION time, not at skill-selection time. The
// first attempt realigned when the skill was chosen, which left the guest's
// hero TARGET selection still drawing afterwards -- so stuns (rolled late)
// lined up while damage and dodges (rolled in between) did not. The sender
// captures its state immediately before executing, so the receiver has to
// restore it at exactly the same point.
// rules_state, when given, receives the sender's Rules stream state too (0 = none).
int32_t TakeRngCorrection(int32_t* rules_state = nullptr);

// Is a decision for this actor in hand that this turn can use (expected_seq 0 =
// any)? One with another turn's number is not: it is stale, or not ours yet.
bool HasUsableRemoteAction(uint32_t actor_guid, uint32_t expected_seq);
// This machine's fight is over: whatever was still queued for it is not for the next.
void ForgetRemoteActions();
// Host: send every decision still waiting to be played to these players again (a
// bit per player) -- they were loading when it was relayed.
void ResendPendingDecisions(uint8_t players);
// ...or one already taken for the turn now being played and not yet executed.
bool RemoteDecisionInHand(uint32_t actor_guid);
// Narrower: another player's decision for this unit has been TAKEN and the engine
// has not played it yet -- the turn is on its way and cannot be stopped.
bool RemoteDecisionTaken(uint32_t actor_guid);
// Whose turn the battle is on now (0 = nobody's): forgets a taken decision once
// the turn has moved on.
void NoteActingUnit(uint32_t actor_guid);

// Look at a pending action without consuming it. Used while the hero path is
// still observing: the guest resolves and logs what it WOULD do before it is
// allowed to actually substitute anything.
bool PeekRemoteAction(uint32_t actor_guid, ActionMsg* out);

// Send a decision this side OWNS. Each machine sends what it commands: the host
// its heroes, the guest its monsters.
//
// Always from the EXECUTION seam, never from target selection. Monster actions
// used to be sent when the target selector ran, and at that point only the
// single chosen rank is known -- so a Necromancer AoE went out carrying one
// target while the decision actually had two, and the receiver faithfully
// applied "1 of 1". The full target list does not exist until execution.
// `move_ranks` matters only for ActionKind::Move: a move is fully described by
// the shift, and carrying it inside the decision means the receiver needs
// nothing else to reproduce the turn.
void SendDecision(uint32_t actor_guid, int32_t skill_id, ActionKind kind,
                  const uint32_t* target_guids, int target_count,
                  uint8_t target_rank, uint32_t seq, int8_t move_ranks = 0,
                  uintptr_t actor = 0);

// The decision index this side is about to execute, counted from 1. Both
// machines run the same sequence, so it is a shared clock.
void SetExpectedSeq(uint32_t seq);

// Consume the target rank armed by the TakeRemoteSkill above. Returns false
// for kNoTarget, so an untargeted remote skill leaves the engine's (empty)
// vector alone instead of writing 255 into it.
bool TakeRemoteTarget(uint8_t* target_rank);

// About the remote decision whose target is armed (call before TakeRemoteTarget):
// a FRIENDLY skill (its rank is on the acting unit's own side), and one aimed only
// at the acting unit itself (a self skill: its rank is never written).
bool ArmedRemoteIsFriendly();
bool ArmedRemoteTargetsOnly(uint32_t actor_guid);

// The target GUIDs of the action TakeRemoteSkill just consumed.
//
// Armed at skill-select time but needed at execution time, because that is
// where the engine hands over the target vector to rewrite. Returns how many
// were written, 0 if none are armed.
int TakeRemoteTargetGuids(uint32_t* out, int max);

// The brain cooldowns that came with the decision TakeRemoteSkill consumed, for
// its actor (brain_cooldowns.h). Returns the entry count, 0 if none are armed;
// consuming clears them.
int TakeRemoteCooldowns(uint32_t* actor_guid, int32_t* keys, int32_t* vals, int max);

// Blocks until an action for this actor arrives, pumping the socket while it
// waits. Returns false when its owner is no longer connected, in which case the caller falls back to the
// local AI and the two battles have diverged.
//
// This is the turn gate, and it deliberately stalls the calling thread. The
// alternative -- acting on whatever happened to have arrived -- is what the
// first test did, and it desynced on turn one: the host reached the Bone
// Soldier before the guest had decided anything, so it used its own brain
// while the guest used skill 1. On a LAN the wait is a few milliseconds.
bool WaitForRemoteAction(uint32_t actor_guid);
// Keep the window alive while this thread waits inside the engine (repaints and
// focus only; it does not advance the game).
void PumpMessages();

// How many turns fell through the gate on a timeout. Any nonzero value means
// the two battles are no longer the same battle.
unsigned long GateTimeouts();

} // namespace ddc
