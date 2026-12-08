#pragma once
#include <cstdint>
#include "net.h"

namespace ddc {

// DEVELOPER TEST ONLY ([diag] test_take_loot): answer the game's dialogs while on.
void TestDismissDialogs(bool on);

// THE HOST'S HAMLET, LIVE ON EVERY GUEST (2026-10-22, user: "whenever the host
// opens the weapon menu, the guests see all menus open").
//
// Every guest loads the host's campaign, so all the Hamlets start identical, and
// the guests' own input there is held (input_gate: the host runs the town). The
// host's input in the Hamlet -- clicks, the wheel, keys, and where the mouse is --
// goes to the guests in the game's own 1920x1080 layout units (window_label.h)
// and is replayed there through the same path scripted input takes (remote.cpp).
// Each guest's game then opens the same windows as the host's, as they happen,
// whatever the shape of each player's window.
//
// THAT IS THE VIEW, NOT THE SYNC. A replayed click can miss (a game still fading
// the town in takes it as a hover) and anything random (Tavern gambling) can come
// out differently. So the estate is checked from the engine's own saves: every
// estate file the host's game saves in the Hamlet is fingerprinted and sent; each
// guest pairs those with its own saves, and a difference makes it reload the
// host's save (details in hamlet_mirror.cpp). The host's save also reaches every
// guest at embark, so nobody leaves the Hamlet different from the host.

// Host, from the SDL_PollEvent hook: one input event the game is about to take.
void HamletMirrorHostEvent(const void* sdl_event);

void OnPeerHamletInput(const HamletInputMsg& m);

// Guest: the host's game saved one of the estate files in the Hamlet.
void OnPeerHamletSave(const HamletSaveMsg& m);

// Every overlay frame: notices this game arriving in or leaving the Hamlet; the
// host sends which screen it shows, and lets go of an Escape it held back.
void HamletCheckFrame();

// WHICH SCREEN EACH GAME SHOWS (the town view, a building, the game menu), read
// from the engine. The host sends its own in order with its input; a guest that
// shows another screen stops replaying the host's input until both agree, and one
// left inside a building the host has left reloads the host's save. The host's
// Escape that opens its own game menu is never sent. Details in hamlet_mirror.cpp.
void OnPeerHamletScreen(const HamletScreenMsg& m);

// The game menu (Escape) is up on this game -- the engine's own show / hide, any
// screen (town, dungeon, fight).
bool GameMenuOpen();

// How many animations (tweens) the engine is running right now -- its own list,
// the std::map at rva 0x26250F8 that 0x35CC30 walks every frame. -1 unreadable.
int EngineTweensRunning();

// The engine has a save file queued or being written by its storage thread
// (Storage+0x110 / +0x150, the two command deques). Never unload or overwrite the
// save folder while this is true (2026-12-07).
bool EngineSaveInFlight();

// A line for the player when a guest is not following the host's screen (on the
// guest: why; on the host: who), or nullptr.
const char* HamletScreenNotice();

// Guest: this game's Hamlet was found to differ from the host's (not reloaded --
// the embark puts it right). nullptr when not.
const char* HamletDiffersNotice();

// A GUEST DOES NOT EMBARK BY ITSELF. With the host's clicks replayed, the host's
// final Embark would set off this game's own expedition from its own copy of the
// Hamlet, alongside the host's. The two routines that start an embark
// (Darkest::SetNextState(as_town_visit_finish): 0x6DFB40, and 0x6E7C70) refuse
// on a connected guest; the host's embark brings the guests along (resync.cpp).
void InstallHamletMirror(uintptr_t module_base);

} // namespace ddc
