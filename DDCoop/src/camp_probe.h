#pragma once

namespace ddc {

class Resolver;

// Does the campfire open on both machines?
//
// Camping has never been played in co-op, and it is not a quiet corner: it
// hands out buffs, heals, relieves stress and eats food, all on the party the
// battle snapshots compare. A camp that happens on one side only puts the two
// parties on different numbers before the next fight starts.
//
// READ-ONLY, and it does not sync anything. It answers "did this happen here,
// and when" -- which no log can answer today, because nothing hooks camping.
bool InstallCampProbe(const Resolver& res, int enabled);

// Every frame: notices the campfire screen going away, since nothing announces
// that directly.
void PollCamp();

// Guest: the host's firewood was replayed here and this game's campfire will not
// open by itself (its camp check refused, or the firewood could not be used).
void CampFirewoodWillNotOpen();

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
