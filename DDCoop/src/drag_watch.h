#pragma once
#include <cstdint>

namespace ddc {

// IS SOMETHING HELD ON THE MOUSE?
//
// A hero picked up from the Stage Coach (or the roster) is a DragObject the engine draws under the
// cursor every frame. Unloading the campaign while one is held frees the hero it points at, and the
// next frame's HeroDragObject::Render reads it: a crash. A guest is never the one holding it -- the
// host's press is replayed there -- so the guest's drag ends when the host's release is replayed.
// Leaving the campaign waits for that.
//
// HeroDragObject::Render is hooked and records the frame it drew in. No clock: "held" means it drew
// in this frame or the one before.
void InstallDragWatch(uintptr_t base);

// Once per frame, before the game's logic (PollJoin).
void DragWatchFrame();

// A hero was drawn on the mouse this frame or the previous one.
bool DragHeld();

}  // namespace ddc
