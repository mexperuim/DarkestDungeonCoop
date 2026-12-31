#pragma once
#include <cstdint>

namespace ddc {

// Keep the guests' copy of the campaign current, at the moments it matters.
//
// The only thing that produces matching parties AND matching actor guids is every game
// holding the same save. So the save is sent, never rebuilt piece by piece: one mechanism
// that is correct by construction.
//
// WHEN. On entering a campaign and on embarking (the raid is about to be built, and from
// here on guids matter); when a player joins or returns; and as the repair for anything
// found different: FIX DESYNC, or a check that asks for it (ResyncReason, net.h).
//
// HOW. The host waits until its game has written the save, streams it (save_transfer.h) and
// sends a Resync; the guest runs the ordinary join again (join.h). While a guest loads, the
// host stands still (sync_barrier.h).
void InstallResync(int enabled, int host_profile, int guest_profile);

// Every frame, on the game thread. Host-side; a no-op for the guest.
void PollResync();

// Host: a guest just connected. If the host is already in a campaign, send it
// the current save rather than waiting for a boundary that will not come.
void OnGuestConnected();

// Send the current save now; the guest returns to the main menu and rejoins.
void ResyncNow(const char* why);
// The same for one named player (kNetAllPlayers = everyone): the others are in
// step and keep playing.
void ResyncNowFor(uint8_t player, const char* why, bool after_next_save = false);
// The same, but the save sent must be one the game writes AFTER this call (the host
// plays on meanwhile; the hold starts when it goes out). For a state the host's
// game has not saved yet -- a hero's affliction revealed after the last save.
void ResyncAfterNextSave(const char* why);
// Host: a hero changed rank outside a fight. The engine saves that order only at
// its next save, so a save sent before then carries the OLD order and the guest
// reloads straight back into the mismatch it asked to fix.
void NotePartyReordered();
// True while a FIX DESYNC is waiting for the current fight to end.
bool ResyncDeferred();
// The guest's named co-op slot, or -1 (InstallResync's guest_profile).
int ResyncGuestProfile();
// Developer test only: [diag] test_fix_desync_s=N presses FIX DESYNC on the guest.
void PollTestFixDesync();

} // namespace ddc
