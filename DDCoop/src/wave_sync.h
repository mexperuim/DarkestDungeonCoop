#pragma once
#include <cstdint>

namespace ddc {

class Resolver;
struct WaveStepMsg;

// THE FARMSTEAD'S WAVES ON EVERY MACHINE (wave_sync.cpp).
//
// The Farmstead (Color of Madness) is not walked: the party is teleported from
// area to area, and each wave's area and monsters are rolled by the engine's
// WaveLogic from the Rules dice stream. Onward is a host-only click, so a guest
// never moved on and was reloaded into the host's fight every wave.
//
// Now the host reports every wave roll (which function, the dice before and after,
// what it decided); a guest rolls the same call from the host's dice, compares
// the outcome, and presses its own Onward -- the engine's own button handler --
// once the host's move is complete. A guest that comes out different asks for the
// host's save, as before.
bool InstallWaveSync(const Resolver& res, int enabled);

void OnPeerWaveStep(const WaveStepMsg& m);

// Once per frame, after the engine's own update: a guest presses Onward when the
// host's move has arrived and this game stands where the host stood.
void PollWaveSync();

// A guest that has the host's Onward in hand and has not arrived in the new area
// yet: the host's next fight is on its way here (the host must not reload it),
// and the host's moves into the new area are this game's own to make.
bool WaveFollowPending();

// ...or the host's teleport, reported and not yet made here. The host's area
// moves are then this game's own engine's to make (movement.cpp leaves them).
bool WaveMoveIsOurs();

// The host's wave fight is not to be replayed here yet: this game is still making
// the move, or its raid screen is still arriving (fading in). A fight started under
// the arrival left the guest's screen black for good (2026-10-23); once the screen
// is back at rest the engine starts the wave's fight itself.
bool WaveFightMustWait();

} // namespace ddc
