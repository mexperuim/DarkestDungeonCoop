#pragma once
#include <cstdint>

namespace ddc {

// A HERO (OR MONSTER) SAYS SOMETHING, in the game's own speech bubble
// (2026-12-29: turn alerts and "why
// was my click ignored"). Only in a raid; false when the game would not show
// it (no raid screen, a dead actor, a corpse). The text is the mod's own and
// English; key names it in the game's string map ("ddcoop_<something>").
bool ActorSay(uintptr_t actor, const char* key, const char* text);

// THE TURN ALERT. Called at each skill selection with the acting unit; once per
// turn, when this player decides it and other players are connected: the unit
// says "Your turn!" and the game's taskbar button flashes while the game is not
// the front window. Each can be switched off in the panel (Battle).
void TurnAlert(uintptr_t actor, unsigned turn_key);

// WHOSE TURN IT IS, recorded at each skill selection (battle_probe): the acting
// unit, its owner (a player number, or kGameSeat), and a key that changes with
// every turn.
void NoteTurn(uintptr_t actor, uint8_t seat, unsigned turn_key);

// SAY WHY A CLICK WAS IGNORED (input_gate): once per reason and turn.
//   kIgnoredOthersTurn  in a fight, another player's unit acts: it says who moves it
//   kIgnoredFollowing   in the dungeon outside fights: a hero says the host leads
//   kIgnoredLeaving     a guest wants to end the expedition while the host is still in it
enum IgnoredWhy { kIgnoredOthersTurn = 1, kIgnoredFollowing = 2, kIgnoredLeaving = 3 };
void SayWhyIgnored(IgnoredWhy why);
void ClickAccepted();     // a click got through: the next ignored one is said again

// [ui] turn_bark / turn_flash (1 = on, the default).
void LoadTurnAlertSettings(const char* ini);
bool TurnBarkOn();
bool TurnFlashOn();
void SetTurnBark(bool on);
void SetTurnFlash(bool on);

}  // namespace ddc
