#pragma once
#include <cstdint>

namespace ddc {

class ControllerTable;

// Find where the engine records the unit under the cursor.
//
// Targeting a hero currently works by arithmetic on the mouse position: the
// party is assumed to occupy 6%..46% of the window, split into four equal
// strips. It was calibrated by eye, and it is wrong -- a click meant for rank 4
// arrives as rank 3. Re-calibrating it would just be a better guess, and it
// would still break at a different resolution, with a different party size, or
// when a unit is mid-animation.
//
// The engine does not have to guess. The status bar under the party reads
// "Bone Soldier  HP: 10/10" the moment the cursor crosses that skeleton, so a
// hovered-actor pointer exists somewhere. Reading it gives exact targeting for
// free, and it is the same fact the monster-side target UI will need later:
// to highlight what a monster's skill can reach, something has to know what the
// cursor is on.
//
// So this hunts for it the way the parked skill was found -- by watching real
// memory change during real play rather than by reasoning about it. Each frame
// it scans the RaidDisplay for qwords that equal an actor the controller table
// knows, and logs an offset only when the actor it holds CHANGES. Moving the
// mouse across the party then prints a short trail, and the offset that tracks
// the cursor is the one that names a different unit each time.
//
// Read-only. It never writes and decides nothing.
void NoteRaidDisplay(uintptr_t self);
void InstallHoverProbe(int enabled);
void HoverProbeTick(const ControllerTable& table);

// The unit under the cursor, as the engine sees it. Rank is 0-based; -1 means
// the cursor is not on anyone the controller table knows. Always maintained,
// even with the noisy scan switched off.
// The RaidDisplay this side is drawing, 0 before a raid starts. The monster
// panel is driven through it.
uintptr_t RaidDisplayPtr();

int HoveredRank();
unsigned HoveredGuid();
bool HoveredIsHero();

} // namespace ddc
