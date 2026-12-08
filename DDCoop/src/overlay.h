#pragma once

// The real SDL type, declared at global scope: inside namespace ddc this would
// be a DIFFERENT type that only looks the same, and the backend would refuse it.
struct SDL_Window;

#include <cstdint>

namespace ddc {

// The in-game co-op panel.
//
// WHY AN OVERLAY AT ALL
// Everything the mod needed to tell the player has been going to a log file or,
// at best, the window title bar. That is unusable while playing: a turn waiting
// for input is indistinguishable from a hang, the monster skill list can only be
// read by alt-tabbing to a text file, and there is nowhere to put connection
// state, desync counts, or anything a player would actually act on.
//
// MenaceCoop had a real panel -- host/guest, IP and port, connect, FIX DESYNC,
// pass turn, on-screen banners -- but Menace is Unity, so it could drop UI
// objects straight into the game's own canvas. Darkest Dungeon is native C++ on
// SDL2 + OpenGL with no managed UI to borrow, so the panel has to be drawn.
//
// HOW
// Dear ImGui, rendered from a hook on SDL_GL_SwapWindow -- after the game has
// finished its frame and before the buffers are swapped, which is the one moment
// the GL context is current and the frame is complete.
//
// Input comes from the SDL_PollEvent hook the input gate ALREADY owns. That is
// the neat part: the same choke point that decides whether a click belongs to
// this player also feeds the panel, so there is no second input path to keep
// consistent.
//
// The overlay draws and reads. It does not write game state.
void InstallOverlay(int enabled);

// Steam joining (steam_link.h): become a guest that dials the local relay port,
// with the password the invite carried -- saved, as the Join button saves it.
void JoinThroughBridge(uint16_t local_port, const char* password);

// Called from the SDL_PollEvent hook for every event the game receives.
// Returns true if the panel consumed it and the game should not see it -- a
// click on the panel must not also click the battlefield behind it.
bool OverlayHandleEvent(const void* sdl_event);

// Draws one frame. Called from the SDL_GL_SwapWindow hook, which is the single
// moment per frame when the game has finished drawing, the GL context is
// current, and the buffers have not yet been swapped.
void OverlayRender(::SDL_Window* window);

bool OverlayVisible();
void OverlayToggle();

// AUTO-BATTLE, one switch for either side: the host's heroes play themselves
// (hero_ai.cpp), the guest's monsters are played by the game's own monster
// brain. F8, or the checkbox in the co-op panel.
bool AutoBattleOn();
void ToggleAutoBattle();

// Where the guest's monster skill bar sits, in window pixels: x from the left,
// y up from the bottom. It has to sit beside the engine's monster panel, whose
// own position is a setting too.
void SetOverlaySkillBar(int x, int y);

// Called when the player drags the bar: remembers the new place and writes it
// to ddcoop.ini, so positioning costs one drag rather than a battle per guess.
void SaveOverlaySkillBar(int x, int y);

} // namespace ddc
