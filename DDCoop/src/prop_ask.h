#pragma once
#include <cstdint>

namespace ddc {

class Resolver;

// GUESTS DISARM TRAPS AND USE CURIOS WITH THEIR OWN HEROES (2026-12-30). As with camping
// skills: the guest clicks in its own game, the click becomes a request, the host does it
// for that hero and every game follows. Every request is answered. prop_ask.cpp.
bool InstallPropAsk(const Resolver& res);
void PollPropAsk();

// Guest: may this left press (window pixels) reach the game although input is held? Only on
// a trap or curio within reach, on the guest's own hero, and in the open curio window.
bool PropClickAllowed(int x, int y);

// ...a right press on the pack, outside fights: an item for the guest's own hero, or for the
// open curio. Both become requests (item_sync.cpp AskHostToUse, CurioTakesItem).
bool PackClickAllowed(int x, int y);

// The party inventory was clicked while a curio's window is open here: true = the click was
// about the curio (a guest's becomes a request) and is no use on a hero. item_sync.cpp.
bool CurioTakesItem(uintptr_t item);
// The game has just used an item: was it for the curio, not for the hero?
bool CurioHasItem();

struct PropAskMsg;
struct PropAnswerMsg;
struct PropDoneMsg;
void OnPeerPropAsk(uint8_t from, const PropAskMsg& m);
void OnPeerPropAnswer(const PropAnswerMsg& m);
void OnPeerPropDone(const PropDoneMsg& m);

// The dungeon screen is up with nothing open on it: no curio, trap, obstacle or loot under way.
bool DungeonStandsStill();

// Host's choice ([coop] guest_props, on by default).
bool GuestsMayUseProps();
void SetGuestsMayUseProps(bool on);

} // namespace ddc
