#pragma once
#include <cstdint>

namespace ddc {

class Resolver;

// Borrow the game's own enemy inspect panel for the guest's monster UI.
//
// The hover tooltip is already a monster character sheet -- name, HP, types,
// stats, resistances, and skills by localized name with icons -- drawn by the
// engine for an Actor. Reproducing that by hand would mean solving portrait art,
// skill icons, stat indices and fonts; asking the engine to draw it solves all
// four at once.
//
// Watching first. The builder takes two arguments and which one is the Actor is
// not yet known, so this logs real calls and matches both against the actors the
// battle knows. Calling a renderer with its arguments reversed faults inside the
// draw, which is the one place a mistake takes the whole session.
// panel_x / panel_y move the engine's monster panel by rewriting the position
// the layout file supplied (946, 712), once, in memory. 0 leaves it alone. No
// game file is touched -- the player's own game is unaffected by having the mod
// installed.
// panel_x / panel_y / panel_scale place and size the engine's monster panel by
// borrowing the UI transform for the one call that draws it (scale is a
// percentage: 150 = half as big again). 0 leaves that part alone. No game file
// is touched, and the transform is restored immediately afterwards.
bool InstallMonsterTooltip(const Resolver& res, int enabled, int fade_hunt,
                           int panel_x, int panel_y, int panel_scale);

// Every frame: point the engine's monster panel at the creature the guest is
// being asked to command, so its sheet is on screen while they choose.
// Set around the hero strip's own draw, so the actor-by-index lookup answers
// with the commanded monster only there.
void SetInHeroPanel(bool inside);

// The index Panel_Hero passes to its own actor lookup (panel+0xC8). Identifies
// which of many calls is the panel's own question.
void SetHeroPanelIndex(int index);

// Find which field of Panel_Hero holds the creature it draws. Read-only.


void PollMonsterTooltip();

// Called from inside the UI pass, every frame, so the hovered-actor field is set
// when the engine reads it to decide whether to draw the monster panel. The poll
// alone was too early: the engine's hover detection cleared it in between.
void PinMonsterForThisFrame();

// Draw just the monster sheet, from inside a UI pass whose container we are
// otherwise declining. Used by the guest's banner detour so the hero strip stays
// hidden while the creature's sheet still appears.
void DrawPinnedMonsterPanel();

// Has the panel object been captured yet? It can only be learned by watching the
// engine draw it, so whoever suppresses its container must let it through until
// this is true -- otherwise the panel is hidden before it can ever be found, and
// nothing is drawn in its place.
bool MonsterPanelKnown();


} // namespace ddc
