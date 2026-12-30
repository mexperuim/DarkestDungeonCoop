#pragma once

namespace ddc {

// Per frame: logs each party hero's equipped combat skills when first seen and on
// change (every game); [diag] test_skill_swap=1 swaps one on the host. skill_select.cpp.
void PollSkillSelect();

// A guest: the host changed a hero's equipped skills; applied outside a fight, through
// the game's own toggle, as a click on the character sheet would.
struct SkillSelectMsg;
void OnPeerSkillSelect(const SkillSelectMsg& m);

}  // namespace ddc
