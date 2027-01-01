// turn_dice_sync.h -- a turn's start (bleed, blight, Death's Door) rolled from the host's dice.
#pragma once

namespace ddc {
struct TurnDiceMsg;
// The battle poll first sees bs_before_turn_DOT, before the engine runs it.
void TurnDiceOnTurnStart(unsigned turn_index);
void OnPeerTurnDice(const TurnDiceMsg& m);
// Guest: how many turn starts of the host have come so far.
unsigned TurnStartsFromHost();
void TurnDiceBattleOver();
// Guest, in a loaded fight, once the host's decision count is known here: is this the fight as the host has it now?
void TurnDiceCheckLoadedFight();
// Guest: this fight was loaded in the middle of a turn, and that turn started from the host's dice.
bool TurnTakenOver();
// Host, before every save it sends: whoever loads a fight plays this turn's start again, and needs
// the dice the host rolled it with. Outside a turn it says so, and older ones are forgotten.
void TurnDiceWithSave();
} // namespace ddc
