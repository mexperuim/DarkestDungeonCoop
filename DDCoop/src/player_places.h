#pragma once
#include <cstddef>
#include <cstdint>

namespace ddc {

// HOST: WHO HAS WHICH PLAYER NUMBER, also while they are away and after this game was started
// again. The guests come back in any order; each says who it is (player_key.h) and gets its own
// number, and with it its team ([coop] teams) and its heroes (seats.cpp).
//
// Kept in ddcoop.ini, [players], written the moment something changes, so a host that crashed
// knows as much as one that was closed. A place stays its player's until the host frees it in the
// panel (Teams): nobody new is ever given it, not even when all eight are taken.
//
// player: 1..7 (Player 2 to Player 8), the numbers of seats.h.
uint8_t PlaceOf(const uint8_t* key);             // that player's number, 0 when not known here
uint8_t NewPlace(const uint8_t* key);            // the first free number, now theirs; 0: none is free
bool PlaceKept(uint8_t player);
void FreePlace(uint8_t player);                  // not while that player is connected
const char* PlaceName(uint8_t player);           // the name they last chose, "" when none
void NotePlaceName(uint8_t player, const char* name);

// The heroes as last dealt or passed, one line of text that seats.cpp writes and reads.
void ReadKeptHeroes(char* out, size_t cap);
void KeepHeroes(const char* line);               // written only when it differs

} // namespace ddc
