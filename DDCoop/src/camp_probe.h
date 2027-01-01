#pragma once

namespace ddc {

class Resolver;

// CAMPING, THE SAME ON EVERY GAME (host -> guests).
//
// The host camps; every guest's campfire follows it through its phases, with the host's
// dice for the campfire and the night-ambush rolls, and runs each camping skill the host's
// game performed, with the same hero, target and dice. The meal's cost and healing arrive
// with the supplies and the party state (item_sync, trinket_sync).
// A guest's own camping skill is asked for first: camp_ask.cpp.
//
// Owns: where the host's camp is, and the skills waiting for this game's skills phase.
// Tests: tools/camp_test.py (camp, late, off, ambush, drop, four).
//
// (The name is from when this only watched whether a campfire opened at all.)
bool InstallCampProbe(const Resolver& res, int enabled);

// Every frame: notices the campfire screen going away, since nothing announces
// that directly.
void PollCamp();

// Guest: the host's firewood was replayed here and this game's campfire will not
// open by itself (its camp check refused, or the firewood could not be used).
// screen_not_up: for no other reason than that this game had only just loaded the dungeon.
void CampFirewoodWillNotOpen(bool screen_not_up);

// Host -> guest: the campfire opened or closed. The guest's own screen is not
// driven from here -- it is simply given its input back, because the follower
// hold was swallowing the clicks it needed to leave.
struct CampStateMsg;
void OnPeerCampState(const CampStateMsg& m);

// Host -> guest: a camping skill the host used. The guest runs the engine's own
// Camping::PerformCampingSkill with the same performer, skill and target once its
// camp reaches the skills phase -- buffs, heals, stress and the ambush-chance
// modifiers all come from there. Seen 2026-09-12 23:49: without it the guest's
// ambush chance differed and the same roll ambushed the guest only.
struct CampSkillMsg;
void OnPeerCampSkill(const CampSkillMsg& m);

} // namespace ddc
