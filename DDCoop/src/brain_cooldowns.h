#pragma once
// Monster-brain skill cooldowns (Actor+0x1330: std::map<int skill id, int rounds left>).
//
// Only the game that commands a monster runs its brain, and the brain is what
// counts these down. The others play the commanding game's decision with the brain
// bypassed, so their countdown froze -- and a brain rule that reads it at round
// start (the Foreman's bonus_initiative_desires: an extra Hasten Sowing turn when
// it is ready) fired on one game only. The commanding game sends the acting unit's
// table with its decision; the others write it before they play the same turn.
#include <cstdint>

namespace ddc {

class Resolver;

bool InstallBrainCooldowns(const Resolver& res);

// The actor's table, in the map's own order. Returns the entry count (<= max).
int ReadBrainCooldowns(uintptr_t actor, int32_t* keys, int32_t* vals, int max);

// Makes the actor's table hold these values, through the engine's own map insert
// (the call its save loader makes). Returns how many values changed here.
int WriteBrainCooldowns(uintptr_t actor, const char* name, const int32_t* keys,
                        const int32_t* vals, int n);

} // namespace ddc
