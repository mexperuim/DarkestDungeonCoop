#pragma once

namespace ddc {

// Nobody acts until both sides are there.
//
// THE RACE. A re-sync takes the guest about seventeen seconds: it leaves its
// campaign, returns to the front end, and loads the host's save again. The host
// is not stopped during that, so it can walk on. It did -- the host went ahead
// into a corridor fight the guest never saw, and the two ended up in the same
// battle with different surprise state. Neither player did anything wrong; the
// game simply carried on while its other half was still loading.
//
// No amount of care afterwards recovers that. A divergence introduced before a
// fight begins is already baked into initiative and surprise by the time either
// player can see it, so this has to be PREVENTED rather than detected.
//
// THE RULE. When the host asks the guest to re-adopt the campaign, the host
// stops accepting input until the guest reports it has arrived. The gate that
// already stops a player acting on the other's turn does the stopping; this only
// supplies a second reason to hold.
//
// IT RELEASES ON EVENTS, NEVER ON A CLOCK: the players it waits for have
// arrived, they have disconnected, or the player being held presses F10
// (BarrierStopWaiting). The log says which.
void InstallSyncBarrier(int enabled);

// Hold input from now until the peer has caught up.
void BarrierEngage(const char* why);
// The peer is still here and about to reload (FIX DESYNC mid-fight): hold until
// it has LEFT and come back, not merely until it looks present.
void BarrierEngageForReload(const char* why);
// The player being held has had enough of waiting.
void BarrierStopWaiting();

// Host: a player the host stopped waiting for (F10), who is still loading. Until they are here the game goes on as if
// they were away: the host plays their units and every game is told so (seats.cpp PlayerPresent).
bool BarrierGaveUpOn(uint8_t seat);

// Every frame. Releases the hold once the peer reports it is back.
void PollSyncBarrier();

// For a loop that blocks the game's own frame while the hold lasts (a turn that
// waits where it is): polls the barrier and, on the host, reads the key that
// stops the wait -- the game's event loop is not running there.
void BarrierPumpBlocked();

// Is input being held for a barrier right now?
bool BarrierHolding();

// Why, for the on-screen banner. Empty when not holding.
const char* BarrierReason();

// Host: who has not arrived yet, by name ("" when nobody is known to be missing).
const char* BarrierWaitingFor(const char* (*name)(uint8_t seat));

// Seconds held so far, so the banner can show it is making progress rather than
// looking like a freeze.
int BarrierHeldSeconds();

} // namespace ddc
