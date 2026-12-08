#pragma once
#include <cstdint>

namespace ddc {

// THE NAMES PLAYERS GIVE THEMSELVES (2026-10-22, as in Menace Together). Typed in
// the Connection panel, kept in ddcoop.ini [coop] player_name, sent to the host,
// and the host sends everyone the whole list. Shown on screen -- the cursor dots,
// the Teams buttons, the ping lines. NOT in the log: the log keeps "Host" /
// "Player N", so a bug report carries nothing a player typed about themselves.
constexpr int kPlayerNameLen = 24;        // with the terminator; 16 characters kept

// What to show for a seat: its chosen name, else PlayerName(seat).
const char* DisplayName(uint8_t seat);

// This player's own name ("" when none), and setting it from the panel.
const char* MyChosenName();
void SetMyName(const char* name);

// Wire events (net.cpp).
void NamesOnAssigned();                    // guest: the host has given us our seat
void NamesOnPlayerConnected();             // host: a guest has its seat
void NamesOnPlayerLeft(uint8_t player);    // host
void OnPeerPlayerName(uint8_t player, const char* name);     // host, from a guest
void OnPeerPlayerNames(const char names[8][kPlayerNameLen]);   // seats.h kMaxPlayers  // guest, from the host

} // namespace ddc
