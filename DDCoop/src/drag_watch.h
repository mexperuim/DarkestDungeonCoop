#pragma once
#include <cstdint>

namespace ddc {

// IS SOMETHING HELD ON THE MOUSE? (2026-10-25, release hand test: "tried to recruit
// someone in stage coach, crashed immediately" -- both guests, every time.)
//
// A hero picked up from the Stage Coach (or the roster) is
// a DragObject the engine draws under the cursor every frame. Unloading the
// campaign while one is held frees the hero it points at, and the next frame's
// HeroDragObject::Render (0x7CF060) reads it: ACCESS_VIOLATION at
// Darkest.exe+0x7CF10F. A guest is never the one holding it -- the host's press is
// replayed there -- so the guest's drag ends when the host's release is replayed.
// Leaving the campaign waits for that.
//
// Found from the engine: HeroDragObject::Render is hooked and records the frame it
// drew in. No clock: "held" means it drew in this frame or the one before.
void InstallDragWatch(uintptr_t base);

// Once per frame, before the game's logic (PollJoin).
void DragWatchFrame();

// A hero was drawn on the mouse this frame or the previous one.
bool DragHeld();

}  // namespace ddc
