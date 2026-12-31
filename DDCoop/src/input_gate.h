#pragma once

namespace ddc {

// F10, or the panel button. While waiting for a player who is loading: stop waiting.
// Otherwise it switches the guest's input on or off, for one of the game's own screens the
// follower hold would swallow. It ends by itself when the game moves on, so a forgotten
// release cannot quietly turn the guest loose.
void ReleaseGuestInput();

// Is the guest being held at the MAIN MENU while the join drives it there?
// The loading screen is excluded: its "Press [SPACE] or [CLICK] to Continue"
// has to reach the game.
bool GuestLoadHolding();
int GuestLoadHoldSeconds();
bool GuestInputReleased();

// Decides which of this player's clicks and keys reach the game.
//
// It filters SDL_PollEvent, the single funnel every mouse click, keypress and controller
// press passes through. IAT-patched from DllMain: no trampolines under the loader lock.
//
// Input is dropped only
//   - on every machine, while another player is loading (sync_barrier.h);
//   - on every machine, during a turn that belongs to another player;
//   - on a guest, while the join is loading the campaign;
//   - on a guest, in the Hamlet and in the dungeon outside fights, where the host leads.
//     What a guest may do there goes through as a request to the host: its heroes' camping
//     skills (camp_ask.h), traps and curios (prop_ask.h), items (item_sync.h).
// Escape, the F-keys and the game menu always work. In doubt a click gets through: taking
// input away from a live game is the most user-hostile thing this mod does.
void InstallInputGate();

// Events swallowed so far, and whether the gate is holding right now.
unsigned long InputGateBlocked();
bool InputGateHolding();

} // namespace ddc
