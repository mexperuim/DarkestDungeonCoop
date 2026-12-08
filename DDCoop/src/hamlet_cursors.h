#pragma once
#include "net.h"

namespace ddc {

// THE OTHER PLAYERS' CURSORS IN THE HAMLET (2026-10-22, as in Menace Together).
// The host runs the town; everyone else watches it. A dot per player, in that
// player's colour and labelled with their name, lets a guest point at a hero or
// a building and the host see what they mean -- and the other way round.
//
// The Hamlet screen does not scroll, so a position as a fraction of the game's
// layout frame (window_label.h) means the same spot on every machine, whatever
// the size and shape of its window.

// Every overlay frame: send this player's cursor while in the Hamlet (when it
// moves, at most ~10 times a second) and draw the others'.
void DrawHamletCursors();

void OnPeerCursor(const CursorMsg& m);

} // namespace ddc
