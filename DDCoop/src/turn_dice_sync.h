// turn_dice_sync.h -- a turn's start (bleed, blight, Death's Door) rolled from the host's dice.
#pragma once

namespace ddc {
struct TurnDiceMsg;
// The battle poll first sees bs_before_turn_DOT, before the engine runs it.
void TurnDiceOnTurnStart(unsigned turn_index);
void OnPeerTurnDice(const TurnDiceMsg& m);
void TurnDiceBattleOver();
} // namespace ddc
