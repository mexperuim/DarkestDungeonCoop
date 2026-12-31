#pragma once

#include <cstddef>
#include <cstdint>

namespace ddc {

// DOES THIS GUEST'S GAME HAVE WHAT THE HOST'S CAMPAIGN USES?
//
// Darkest Dungeon lets a campaign choose which DLC it uses, so the question is
// never "do you own the same things" -- it is "can your game load THIS
// campaign". A base-game guest joining a Crimson Court run would otherwise
// receive a save full of heroes, monsters and districts its game cannot build,
// and that surfaces as a desync or a crash with no explanation.
//
// Deliberately NOT checked when connecting: blocking at the menu would stop two
// people playing a campaign that needs nothing either of them is missing. The
// check happens when the campaign arrives, just before the guest would load it.
//
// Both signals are files, not engine internals, so a game patch cannot move
// them: the campaign's own save says which DLC it initialised, and the install's
// `dlc` folder says what is there.

// What the campaign in `profile_dir` uses, and what this install has, as Steam
// app ids. Return the number written.
int CampaignDlc(const char* profile_dir, uint32_t* ids, int max);
int InstalledDlc(uint32_t* ids, int max);

// "The host's campaign uses The Crimson Court, which this game does not have."
// False (and `text` empty) when the campaign can be loaded here.
bool MissingDlcForCampaign(const char* profile_dir, char* text, size_t cap);

// WHY A PLAYER CANNOT LOAD THE HOST'S CAMPAIGN, for the notice on screen ("" = no problem):
// a DLC is missing, or the campaign could not be saved on that PC. The guest finds it and
// tells the host. `player`: whose problem it is, on the host (0 on a guest: its own).
void SetJoinProblem(const char* title, const char* text, uint8_t player = 0);
const char* JoinProblemTitle();
const char* JoinProblem();
uint8_t JoinProblemPlayer();

} // namespace ddc
