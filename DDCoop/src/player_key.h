#pragma once
#include <cstdint>

#include "net.h"

namespace ddc {

// WHO A GUEST IS, so that a player who comes back is the same player.
//
// The host used to number the guests in the order they connected: two that restarted at the
// same moment came back in whichever order their PCs were ready, and with the numbers their
// teams and heroes were swapped. Now each guest says who it is before the host lets it in
// (MsgType::PlayerKey, the first message on the encrypted link), and the host gives that
// player its old number back (net.cpp, SeatGuest).
//
// The key says nothing about the person: it is made from a random number kept in ddcoop.ini
// ([net] player_key), the PC's name (a mod folder copied to a friend is still two players) and
// the host's number (another host sees another key, so none can pass for this player somewhere
// else). The host remembers it over its own restarts (player_places.h).
void MakePlayerKey(const uint8_t* host_number, uint8_t* out);     // kPlayerKeyLen bytes each

// Host: the same for every guest and every run, and nothing its own player_key could be told from.
void HostNumber(uint8_t* out);

} // namespace ddc
