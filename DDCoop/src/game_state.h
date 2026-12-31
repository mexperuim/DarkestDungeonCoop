#pragma once
#include <cstdint>

namespace ddc {

// Where the game is: menu, hamlet, dungeon, battle.
//
// Darkest::UpdateStateInternal is one switch over a single global, and
// Darkest::LoadGameAndPickState chooses the value it will next hold. So one global names the
// game's whole position: it is what a machine reports to the others, and what join.cpp
// writes to load a campaign. This file only reads it.
void InstallGameStateProbe(int enabled);

// Called every frame. Logs the state only when it CHANGES, so a session prints
// a short readable trail rather than a wall.
void PollGameState();

// The current state, or -1 if it cannot be read.
int CurrentGameState();

// A readable name for a state value, for the overlay. Values were read live;
// anything unrecognised prints as a number rather than a guess.
const char* GameStateName(int state);
const char* GameStateInWords(int state);   // for the panel: where a player is

} // namespace ddc
