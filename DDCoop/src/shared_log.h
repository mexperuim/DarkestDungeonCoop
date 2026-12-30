#pragma once
#include <cstddef>
#include <cstdint>

namespace ddc {

// SHARED LOGS: while connected, each game sends its co-op log to the other players'
// games, so one bug report covers everyone. Masked BEFORE it leaves the PC (the bug
// report's own masking: password, invite code, addresses, Windows and PC name, Steam
// ids, e-mail). ASKED FIRST: the first time a player is connected the game asks on
// screen, and nothing is sent before the answer. It is kept ([log] share=1 / 0) and
// can be changed in the panel. shared_log.cpp.

// Every player-level log line, from log.cpp (any thread, log lock held). Only queued.
void SharedLogLine(const char* ts, const char* text);

// Per frame: sends what is queued, a little at a time.
void PollSharedLogs();

// A piece of another player's log arrived. `player` is the seat the host vouches for.
void OnPeerSharedLog(uint8_t player, const char* text, size_t len);

// Host: may this player's piece be taken and passed on, or is it flooding?
bool SharedLogWithinLimit(uint8_t player, size_t len);

bool LogSharingOn();
// Connected, and this player has not said yes or no yet: the question is up.
bool LogSharingAsk();
void SetLogSharing(bool on);

// "ddcoop-shared-<role>-player<N>.log" for a seat; the bug report collects these.
void SharedLogLeaf(bool host_role, uint8_t player, char* out, size_t cap);

} // namespace ddc
