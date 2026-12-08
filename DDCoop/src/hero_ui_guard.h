#pragma once

namespace ddc {

class Resolver;

// Keep the hero UI out of a monster's player-controlled turn.
//
// Making a monster answer "I am player-controlled" (see player_monster.h) works:
// the AI is never consulted and the engine WAITS on the turn while it carries on
// rendering, animating and playing music. But the same branch also drives the
// hero UI, and that assumes it has been handed a hero:
//
//     EXCEPTION ACCESS_VIOLATION -- tried to read address 0x52C
//     in Panel_DungeonView::Show_Area +0xD1C
//     from RaidUI::Screen::RaidDisplay::PrePanelShowInternal +0x136
//
// Two ways out. Satisfy that UI so a monster turn looks exactly like a hero turn
// -- marker, skill bar, target highlighting -- or suppress it and drive the
// choice from the mod's own panel. This is the second: it removes the freeze and
// the flicker, which is most of the actual pain, for one bounded change instead
// of an open-ended hunt through a UI subsystem that assumes Hero everywhere.
//
// It is also the survey work for the first option. To suppress the hero UI you
// have to learn exactly which calls it makes on a monster's turn, which is the
// same map needed to satisfy them.
//
// Resolved by a string anchor unique to Show_Area, not a hardcoded address.
// `enabled`: 0 off, 1 install the hook but suppress nothing, 2 also suppress.
// Level 1 is the default -- see the note in the .cpp on why suppression turned
// out to cause more than it prevented.
bool InstallHeroUiGuard(const Resolver& res, int enabled);

// Set while one of this side's player-controlled monsters is taking its turn.
// The guard only suppresses during that window; every other call goes through
// untouched, so ordinary rendering is unaffected.
void SetMonsterTurnActive(bool active);
bool MonsterTurnActive();

// How many calls were suppressed -- if this is 0 when a monster turn crashed,
// the guard is watching the wrong function.
unsigned long HeroUiSuppressed();

} // namespace ddc
