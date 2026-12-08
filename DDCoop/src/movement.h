#pragma once

#include <cstdint>

namespace ddc {

// The room the party is standing in, as the engine names it (e.g. "coAD"), or
// "" outside a raid. Used to label a save point with WHERE it was taken, so a
// list of them is something a player can choose from rather than a list of
// names they have to remember.
void CurrentAreaLabel(char* out, size_t cap);

// The guest walks where the host walks.
//
// WHY THIS AND NOT MORE RE-SYNCING. Re-adopting the host's save puts the guest
// in the right room, but costs ~17 seconds of reload. That is fine once per
// embark and impossible once per corridor, so staying together needs a cheap
// mechanism of its own.
//
// WHAT CROSSES THE WIRE. A room's identity, twice over:
//
//   name   Area+0x18, a short string -- "rooA", "corB". Measured IDENTICAL on
//          host and guest for the same room, from different heap pointers.
//   index  the slot in the Raid's area vector at Raid+0x740. The player's walk
//          mapped rooA->0, corA->1, rooB->2, corB->3, rooD->6.
//
// Both, deliberately. The names look AUTHORED, and this was measured in a
// hardcoded plot dungeon -- a procedurally generated map may not carry them. An
// index survives generation. Conversely, if the two sides ever built their
// vectors in a different order, the index would silently point at the wrong room
// and only the name would catch it. Sending both means either failing alone is
// DETECTED rather than acted on: the guest refuses to move when they disagree.
//
// HOW THE MOVE HAPPENS. Raid::MoveToArea (rva 0x613370) -- the function the game
// uses itself, which sets the current area and then calls Area::Enter. Driving
// the arrival directly would skip whatever the move does around it.
void InstallMovement(int enabled);

// Host side, every frame: notice the party changed area and tell the guest.
void PollMovement();

// A guest has just followed the host's retreat: its own engine now walks the party
// out of the fight. The host's area moves wait until that walk-out is over.
void NoteRetreatFollowed();

// Guest side: a move arrived.
void OnPeerAreaMove(const char* name, int index);

// Perform a pending move. Called AFTER the game's own logic for the frame, never
// during it.
//
// Calling into the engine from the start of UpdateLogicInternal is how the
// rejoin crashed: Darkest::ToMainMenu freed the campaign and the rest of that
// same frame walked the freed structures. Area::Enter loads assets and rebuilds
// presentation, so it gets the same caution -- the move is queued and applied at
// the end of the frame instead.
void ApplyPendingMove();

// A guest: an area move from the host is waiting to be made here.
bool AreaMoveOnItsWay();

// Guest: the host's position along its current area. Applied after the engine
// tick, only once the guest stands in the same area and no fight is running.
void OnPeerPartyPos(int index, float pos, float torch);
void ApplyPendingPartyPos();
// Stand a hero figure at x with its walk cleared, as the encounter starter does.
bool StandHeroAt(uintptr_t hero, float x);

// Set the party's torchlight the way the engine changes it (FUN_140606990), so the
// heroes' light-dependent buffs are re-evaluated. *before gets the old value.
bool SetTorchLikeEngine(float value, float* before);
// Guest: the host's heroes' x and walking speed, in party order. The guest's
// heroes walk toward them (see the walk guide in movement.cpp).
void OnPeerHeroX(const float* xs, const float* vxs, int n);

} // namespace ddc
