#pragma once
#include <cstdint>

namespace ddc {

class Resolver;
struct ItemUseMsg;
struct ItemRefusedMsg;

// Items the host uses on its heroes in the dungeon -- food, bandages, herbs -- and
// the ones a guest uses on its own hero during that hero's turn in a fight.
//
// These change HP, hunger, bleeds and buffs on the host only, so the next fight
// starts from different numbers on each side. The engine's own entry point is
//
//   DungeonController::HeroUseItem(controller, hero, inventory, slot, mode)
//                                                                  rva 0x429750
//
// with the party inventory at Raid+0x218. The host hooks it and sends which item
// went to which hero; the guest finds the same item in its own party inventory
// and makes the same call with its own controller, which is captured from the
// controller's per-frame update (rva 0x427640) because the guest never uses an
// item on its own.
bool InstallItemSync(const Resolver& res, int enabled);
void PollItemSync();

// The host, for a guest's curio (prop_ask.cpp): an item by the game's type and id hashes --
// is one in the party's pack; use it on this hero exactly as a click in the pack would.
bool PartyHasItem(uint32_t type_hash, uint32_t id_hash);
bool UseItemAsClicked(uintptr_t hero, uint32_t type_hash, uint32_t id_hash);

void OnPeerItemUse(const ItemUseMsg& m);
// Guest: the host did not use an item this player asked for; the hero says why.
void OnPeerItemRefused(const ItemRefusedMsg& m);
// Apply the item uses another player made during this hero's turn (the host's on
// a guest; a guest's, for its own hero, on the host and the other guests).
void ItemSyncApplyInFight(uint32_t actor_guid);
// [diag] fight_item only: use that item on this hero, once per call.
// True once this fight's test is done (false: not this hero's turn -- try again).
bool ItemSyncTestUseInFight(uintptr_t hero);

// Rooms the party has explored (Area+0x110, "knowledge") and the party inventory's
// totals follow the host too, polled from PollItemSync outside fights. The guest is
// moved room to room rather than walking, so it never learned the map -- the camp
// check wants another room at knowledge 3 and failed on the guest -- and food eaten at
// camp or to hunger, torches and the rest were only ever spent on the host.
struct AreaKnowledgeMsg;
struct PartySuppliesMsg;
void OnPeerAreaKnowledge(const AreaKnowledgeMsg& m);
void OnPeerPartySupplies(const PartySuppliesMsg& m);
struct PartyLayoutMsg;
void OnPeerPartyLayout(const PartyLayoutMsg& m);

} // namespace ddc
