#pragma once
#include <cstdint>

namespace ddc {

class Resolver;

// Why the retreat button is or is not there, measured rather than guessed.
//
// Retreat is how a party survives a fight that has turned, and a player reported
// it never becoming available in co-op. Nothing in this mod touches retreat, so
// the cause is either the game's own rules for that quest or a side effect of
// something else we do -- and ShowRetreatButton has five separate early returns,
// any one of which would look identical from the outside.
//
// WHAT THE PROBE FOUND. Nothing hides the button: retreat worked on the host
// (pressed, and Battle::CampaignPartyRetreat ran) and did not happen AT ALL on
// the guest. The bug was never a gate, it was that retreat is not synced -- one
// game walked out of a fight the other was still in.
//
// So this now does two jobs: it still reports the gates, and it carries the
// retreat across. The gate reporting stays because the earlier "it didn't even
// enable" has still not been reproduced, and when it comes back the log will
// say which of the five returns fired.
// `gate_report` hooks the per-frame reader that explains why the retreat button
// is or is not on screen. Off by default: it has answered its question, and it
// reads Raid fields every frame in a process that also runs the real campaign.
// The retreat SYNC is always installed -- that is gameplay, not diagnostics.
bool InstallRetreatProbe(const Resolver& res, int enabled, int gate_report);

// The host retreated; the guest must leave the same fight.
//
// Recorded here and performed by PollRetreatSync on the game's own thread: the
// call re-enters the engine, which a socket-read thread must never do.
void OnPeerPartyRetreat(int reason);

// The host's retreat roll failed on `guid`'s turn, rolled with `dice` after `fails`
// failed attempts. Played by this game's retreat panel when it reaches the same
// turn (RetreatFailedMsg, net.h).
void OnPeerRetreatFailed(uint32_t guid, int dice, int fails);

// Retreat the party from the live battle, as the retreat button does (developer
// hero AI only). Call from the game's own thread while a hero's turn is waiting
// in skill selection -- the moment the button itself is pressed.
bool RetreatPartyNow(uintptr_t battle);
void RetreatTestOnHostTurn(uintptr_t battle);   // [diag] test_retreat
void PollRetreatSync();

// A guest: the host has retreated and this game has not followed yet. The host's
// next report says it is out of the fight, and a check that read that before the
// retreat was played took it for a stuck turn and sent the guest to its main menu
// (reproduced 2026-10-22 -- the Collector report).
bool HostRetreatPending();

} // namespace ddc
