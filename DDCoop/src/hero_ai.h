#pragma once
#include <cstdint>

namespace ddc {

// A hero combat AI for unattended testing ([diag] hero_ai=1, host only).
//
// WHY NOT THE ENGINE'S AUTOBATTLE. [diag] auto_heroes switches on the game's own
// autobattle, which picks uniformly-weighted random usable skills and random
// targets. Played on a real campaign it healed while enemies stood, spread its
// damage across the whole enemy line, and dragged a fight out until the
// stall-reinforcements arrived. A test harness that loses heroes cannot be left
// running.
//
// HOW IT PLAYS. At the engine's own autobattle seam (FUN_14059dfc0, which the
// dispatcher calls whenever the autobattle flag is set) it asks the engine the
// same questions the engine asks there -- how many combat skills, which one is
// skill N, is it usable, which actors can it reach -- and scores the answers
// instead of rolling dice:
//   - heal an ally who is low, when a heal is available
//   - otherwise attack: prefer creatures that summon, buff or deal stress, then
//     whatever is nearly dead, then whatever is already hurt; corpses last
//   - if nothing it understands fits, the engine's own choice stands
// The target it wanted is written into the engine's target list at execution,
// and only if the engine's own valid-target list still contains it, so every
// action is one the game would have allowed from the UI.
//
// Nothing here is random, so the host's RNG stream is not advanced by deciding.
void InstallHeroAi(uintptr_t module_base, uintptr_t autoselect_fn, int enabled);
bool HeroAiEnabled();        // verified AND switched on
bool HeroAiAvailable();      // verified for this build (can be switched on)

// The engine's own "can this actor use this skill now" (in rank AND something to
// hit), for any actor. False when the check is unavailable on this build.
bool EngineSkillUsable(uintptr_t battle, uintptr_t actor, uintptr_t skill);

// No skill of this hero's can be used now and it cannot move (no other hero to
// change places with). The engine's autobattle then picks nothing and SKIPS the
// turn -- no skill, no pass, nothing for the other machines to follow: they wait
// on it for good (a lone Vestal stuck in rank 1, 2026-10-23). The mod passes
// instead (battle_probe WantPassTurn): the engine's own pass, which is sent.
bool HeroHasNothingToDo(uintptr_t battle, uintptr_t actor);

// One of the actor's COMBAT skills (the engine's own list, which includes the
// move skill) by id; 0 if none or the check is unavailable.
uintptr_t FindCombatSkillById(uintptr_t actor, int32_t skill_id);
void SetHeroAiActive(bool on);

// From the autobattle selector hook. Returns the skill to use, or 0 to let the
// engine decide.
// allow_move=false when answering a turn held in skill selection: a move parked
// there never executed (the engine wants its destination through targeting).
uintptr_t HeroAiChoose(uintptr_t battle, uintptr_t actor, bool allow_move = true);

// From the Do*Skill hooks, before the decision is logged or sent: points a
// single-target skill at the target chosen above.
void HeroAiApplyTarget(uintptr_t battle, uintptr_t actor, uintptr_t skill,
                       uintptr_t* targets);

// RETREAT. Asked at the controller call site, before the engine consults the
// autobattle flag: true means "this fight is lost, wait for me". The turn then
// waits in skill selection like a human's, HeroAiPollTurn retreats from the frame
// poll, and if the party is still in the fight a moment later (a fight that
// cannot be left) it parks its best skill instead. At most one attempt a battle.
bool HeroAiWantsRetreat(uintptr_t actor);
bool HeroAiRetreatPending(uintptr_t actor);
void HeroAiPollTurn(uintptr_t battle, uintptr_t actor);
void HeroAiBattleOver();

// MOVING. When a hero stands where none of its skills work (or has nothing useful
// to do) the AI picks its move skill and the rank to head for. The move hook
// passes the engine's amount through HeroAiAdjustMove, which points it at that
// rank, and reports every move to HeroAiLearnMove so the direction of an amount
// is measured, not assumed.
int HeroAiAdjustMove(uintptr_t actor, int amount);

// The hero AI chose to move this actor on this turn, to rank index *want. The
// engine plays a Move skill handed to it as a skill as nothing at all (Vestal
// "moves from rank 1" every turn and stays there, 2026-10-23): the move is made
// the way the Move button makes it, Actor_MoveSkill at target selection
// (battle_probe.cpp), which consumes the plan through HeroAiAdjustMove.
bool HeroAiPendingMove(uintptr_t actor, int* want);
void HeroAiLearnMove(int amount, unsigned mask_before, unsigned mask_after);

} // namespace ddc
