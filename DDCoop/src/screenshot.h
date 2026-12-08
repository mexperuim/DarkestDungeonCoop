#pragma once

namespace ddc {

// A picture of this game's own frame, on demand, without touching the desktop.
//
// The mod is developed by looking at the screen: every UI change so far has cost
// the player a fight to look at it and describe it back. A screen grab from
// outside the game cannot do the job -- two Darkest Dungeon windows overlap each
// other while testing, and whichever one is behind captures as black. Reading
// the frame the game just drew, from inside its own GL context, works for the
// hidden window, the minimised window and the window nobody is looking at.
//
// FILE-TRIGGERED so a script can drive it: writing <exe dir>\ddcoop-shot.req
// asks for one, and <exe dir>\ddcoop-shot.raw plus ddcoop-shot.ready appear when
// it has been taken. The raw file is a 16-byte header ("DDSHOT01", width,
// height as little-endian uint32) followed by width*height RGBA rows, TOP DOWN.
// tools\shot.py turns that into a PNG; no image encoder is linked into the mod.
//
// Developer setting ([diag] screenshot=1). No release enables it.
void InstallScreenshot(int enabled);

// Called at the very end of the frame, after the overlay has drawn, with the
// game's GL context current. Takes a shot only when one has been asked for.
void CaptureIfRequested(int width, int height);

} // namespace ddc
