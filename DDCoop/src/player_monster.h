#pragma once
#include <cstdint>

namespace ddc {

class RttiIndex;

// Make player 2's monsters answer "I am player-controlled".
//
// THE MECHANISM, measured rather than guessed at.
//
// The battle state machine's skill-selection case asks the acting actor one
// virtual question:
//
//     controller = actor->vtable[4]();
//     if (controller == 0)  -> consult the AI, which answers instantly
//     else                  -> skill = actor->parked_0x8E0, and WAIT for it
//
// and the two implementations are trivial:
//
//     Hero::slot4(this)  { return this; }     // 4 bytes
//     Monster::slot4()   { return 0; }        // 3 bytes
//
// That is the entire difference between a turn that must be answered
// immediately and a turn the engine will happily wait on -- rendering,
// animating and playing music -- until a choice appears. It is why hero turns
// never froze the game and monster turns always did.
//
// Confirmed by watching a live hero turn: Actor+0x8E0 sits at 0 for the whole
// wait and becomes the chosen skill pointer the instant the player clicks.
//
// So this swaps slot 4 on the Monster vtable for a thunk that returns the actor
// for monsters THIS side commands, and null for everything else. The engine then
// treats them exactly as it treats heroes.
//
// WHY THIS MIGHT NOT WORK, AND WHAT TO WATCH FOR
// The player branch has further conditions on the returned object -- fields at
// +0x12A0, +0x1028, +0x102C, +0x1296 -- which are satisfied for heroes and
// unknown for monsters; they are logged on the first turn. The engine may also
// try to draw hero UI for something that is not a hero. This is the first change
// that makes the game treat one kind of object as another, so it is off unless
// asked for, and the log says what it saw.
bool InstallPlayerControlledMonsters(const RttiIndex& rtti, int enabled);

// The table used to decide which monsters are ours.
class ControllerTable;
void SetPlayerMonsterTable(const ControllerTable* table);

bool PlayerControlledMonstersActive();

// How many slot-4 calls were answered "the player" versus left alone. The
// second number should dwarf the first: only one call site is meant to change.
void LogPlayerMonsterCounters();

// Put the autobattle flag back. Called every frame the acting actor is not a
// monster this side commands, so the guest's heroes keep the selector they need.
void RestoreAutobattle();

// Every frame: the guest keeps the autobattle flag set (what -enable_autobattle
// does), so a host hero's turn completes on the guest without a click; a game
// that stops being the guest has it cleared again.
void EnsureGuestAutobattle();

// A turn's identity is (actor, decision clock). The engine leaves last turn's
// skill parked in Actor+0x8E0, so a claimed turn must have it cleared before the
// engine reads it -- otherwise the turn fires instantly on a stale decision.
void NoteTurnAnswered(uintptr_t actor, unsigned long clock);
bool TurnAnswered(uintptr_t actor);
bool TurnCleared(uintptr_t actor);
bool AutobattleHeld();

} // namespace ddc
