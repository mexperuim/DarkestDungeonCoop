#pragma once
#include <cstdint>

namespace ddc {

// Keep the guest's copy of the campaign current, at the moments it matters.
//
// THE SHAPE. The guest plays the host's campaign, and the only thing that has
// ever produced matching parties AND matching actor guids is both sides holding
// the same save. A copy taken once at launch goes stale the moment the host
// recruits, upgrades, or changes the party -- so it is refreshed instead of
// replicated.
//
// WHY NOT REPLICATE THE HAMLET. Recruiting, provisioning, upgrading, quest
// selection, trinkets, stress relief -- each would need its own message and its
// own apply path, and each is a chance for the two campaigns to drift apart
// SILENTLY. That is a second implementation of the town, kept in agreement with
// the first by hope. Copying the save is one mechanism that is correct by
// construction.
//
// WHEN. Two boundaries:
//   - entering a campaign: the guest needs the campaign at all
//   - embarking: the raid is about to be built, and from here on guids matter
// Between them the copy is allowed to be stale, because nothing the guest does
// with a stale town affects anything.
//
// HOW. The host copies its own profile directory over the guest's, then sends a
// Resync. Both are plain files under Documents\Darkest now -- which is precisely
// what switching the engine off Steam storage bought. The guest then re-runs the
// ordinary join, so re-adopting a campaign is the same code path as adopting one.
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

// Make profile_<to> an exact copy of profile_<from> (copies, then deletes what
// <from> lacks). False if <from> holds no save or any file failed.
bool MirrorProfile(int from, int to, int* copied, int* pruned);

} // namespace ddc
