#pragma once

namespace ddc {

// Give the guest its input back for a minute (F10, or the panel button), for
// the game's own screens that the follower hold would otherwise swallow -- the
// quest-complete prompt being the one that stopped a session. It resumes by
// itself, so a forgotten release cannot quietly turn the guest loose.
void ReleaseGuestInput();

// Is the guest being held at the MAIN MENU while the join drives it there?
// The loading screen is excluded: its "Press [SPACE] or [CLICK] to Continue"
// has to reach the game.
bool GuestLoadHolding();
int GuestLoadHoldSeconds();
bool GuestInputReleased();

// Stops a player acting for actors they do not own.
//
// This is the piece that makes the mod a game rather than two synchronised
// simulations: without it, either player can click any turn, and "one player
// controls half the squad" is a description of the log rather than of the
// rules.
//
// It filters SDL_PollEvent, which is the single funnel every mouse click,
// keypress and controller press passes through. IAT-patched from DllMain for
// the same reason the single-instance bypass is: no trampolines under the
// loader lock.
//
// DELIBERATELY NARROW. Input is dropped only while the engine is in
// bs_turn_select_skill or bs_turn_select_targets AND the acting actor belongs
// to the other player. Everywhere else -- menus, town, inventory, a resolved
// battle, an unowned or unknown actor -- every event passes untouched. Taking
// input away from a live game is the most user-hostile thing this mod does, so
// the failure mode is chosen to be "a stray click gets through", never "the
// player cannot use their own game".
void InstallInputGate();

// Events swallowed so far, and whether the gate is holding right now.
unsigned long InputGateBlocked();
bool InputGateHolding();

} // namespace ddc
