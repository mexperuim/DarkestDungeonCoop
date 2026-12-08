#pragma once
#include <cstdint>

namespace ddc {

// Where the game is: menu, hamlet, dungeon, battle.
//
// This is the spine of "the guest follows the host". The guest is not playing a
// campaign -- it has no estate, no roster, no quest -- so it cannot arrive
// anywhere by playing. It has to be PUT there, and to be put anywhere the mod
// first has to know where "there" is.
//
// Darkest::UpdateStateInternal is one switch over a single global:
//
//     switch(DAT_142a58e64) { case 0xc: ... case 0x12: ... case 0x1b: ... }
//
// and Darkest::LoadGameAndPickState (FUN_1403d6ac0) is what chooses the value
// it will next hold -- 6 to go straight into a raid, other values for town and
// the screens around it. So one global names the game's whole position, which
// makes it both the thing to report to the other machine and the thing to write
// to move this one.
//
// READ-ONLY FOR NOW, deliberately. Every earlier attempt to drive this engine
// went wrong the same way: writing before knowing what the values mean. So this
// only watches and logs, until the log says plainly which number is the hamlet
// and which is a fight.
void InstallGameStateProbe(int enabled);

// Called every frame. Logs the state only when it CHANGES, so a session prints
// a short readable trail rather than a wall.
void PollGameState();

// The current state, or -1 if it cannot be read.
int CurrentGameState();

// A readable name for a state value, for the overlay. Values were read live;
// anything unrecognised prints as a number rather than a guess.
const char* GameStateName(int state);

} // namespace ddc
