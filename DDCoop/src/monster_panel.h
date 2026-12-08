#pragma once

namespace ddc {

// The guest's monster command panel: the space the host's hero UI occupies,
// dressed in the game's own panel art and filled with the monsters instead.
//
//   left, top      panels/panel_banner.png   portrait, name, the skill slots
//   left, bottom   panels/panel_hero.png     health, rank, resistances, roster
//   right          panels/panel_monster.png  skill details and target cards
//
// Everything is clickable: a skill slot chooses the skill (click it again to
// change your mind), a hero card commits the target. Same two steps as the
// keyboard, through MonsterControlUiPickSkill / UiPickTarget.
//
// Drawn on the guest for the whole of every fight, not only while a question is
// open -- the player should always be able to see what they command.

// Once, right after ImGui::CreateContext and before the first frame.
void MonsterPanelInitFonts();

// Every frame, inside the overlay's ImGui frame.
void DrawMonsterCommandPanel();

// The cursor is over the panel, so a click belongs to it and not to the game.
bool MonsterCommandPanelWantsMouse();

} // namespace ddc
