#pragma once

#include <cstdint>

namespace ddc {

// Joining through Steam: invites, "Join Game", no VPN and no port forwarding.
//
// A BRIDGE, NOT A SECOND TRANSPORT. net.cpp stays exactly as it is -- the same
// TCP stream, framing, password handshake and encryption. Each side relays that
// stream through a Steam connection (ISteamNetworkingSockets, P2P over Valve's
// relay network, which needs no open port on anyone's router):
//
//   guest game --TCP 127.0.0.1--> guest bridge ==Steam==> host bridge --TCP 127.0.0.1--> host game
//
// So the host's mod sees a guest connecting from 127.0.0.1, and nothing above
// the socket can tell the difference. The password still applies: it travels in
// the invite, so a friend who accepts it never has to type it.
//
// Everything is looked up at run time in the steam_api64.dll the game already
// loads (the flat API). A game without Steam -- or a Steam that is offline --
// simply has no Steam buttons; joining by IP is untouched.
//
// The invite carries "+ddcoop_join <host SteamID64> <password as hex>". Steam
// hands it to a running game as GameRichPresenceJoinRequested_t, and puts it on
// the command line of a game it has to start.

void InstallSteamLink();

// Once per NetPoll: Steam's callbacks, and the bytes both ways.
void PumpSteamLink();

// Steam is running, logged on, and the networking interface is there.
bool SteamLinkReady();

// Host: open Steam's invite dialog; copy the invite as text (for a friend
// whose overlay is off). Both need hosting to be on.
bool SteamInviteFriends();
bool SteamInviteText(char* out, size_t cap);
// A fresh invite code: every invite sent before stops working (players already in stay).
void SteamNewInviteCode();
// Host: "Join Game" from the Steam friends list (rich presence). Off unless the
// host turns it on, because every friend can read it.
void SteamSetFriendsCanJoin(bool on);
bool SteamFriendsCanJoin();
// Host: the connection from 127.0.0.1:<port> is one of this host's own Steam links (net.cpp then
// also accepts the Steam invite code as its password -- never for a direct-IP join).
bool SteamLinkOwnsLocalPort(uint16_t port);

// Guest: join from an invite text ("+ddcoop_join ..."). False if it is not one.
bool SteamJoinFromText(const char* text);

// A dllmain decision: this launch is a Steam join, so the ini address must not
// be dialled while Steam starts up.
bool SteamJoinPendingAtStartup();

// Guest: connected (or connecting) through Steam rather than by IP.
bool SteamGuestActive();
// Forget the Steam join (the player chose Host, or Join by IP).
void SteamLinkStop();

// One line for the panel: what Steam is doing, in plain words ("" = nothing).
const char* SteamLinkStatus();

}  // namespace ddc
