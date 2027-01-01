#pragma once
#include <cstdint>

namespace ddc {

class Resolver;
struct EffectApplyMsg;

// Effects the host's heroes pick up outside fights from things the guest never
// does itself -- curios (bleed, blight, buffs, debuffs) and the steps it does not
// take (traps, hunger) -- are replayed on the guest through the engine's own
// effect queue, with the host's dice. See effect_sync.cpp.
bool InstallEffectSync(const Resolver& res, int enabled);
void PollEffectSync();
void OnPeerEffectApply(const EffectApplyMsg& m);
struct EffectProcessMsg;
void OnPeerEffectProcess(const EffectProcessMsg& m);
struct DotTickMsg;
void OnPeerDotTick(const DotTickMsg& m);

// The host's step handler (tile_fight.cpp) brackets its call with these, so
// effects queued by a step -- traps, hunger -- are forwarded and nothing else is.
void EffectSyncTestAtFight();   // developer test only
void EffectSyncStepBegin();
void EffectSyncStepEnd();

} // namespace ddc
