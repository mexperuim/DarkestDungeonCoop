#pragma once

namespace ddc {

class Resolver;

// Hooks RngStream::Reseed and logs every named stream's reseed.
//
// force_battle_seed != 0 makes the "Battle" stream reseed with that value
// instead of its own -- which is how the guest is put on the host's RNG. Two
// instances given the same -randomseed still diverge, because -randomseed only
// covers the "Rules" stream while "Battle" is seeded from something else.
bool InstallRngProbe(const Resolver& res, int force_battle_seed);

// The Battle stream's CURRENT state word.
//
// Same seed is not the same sequence: if the two instances draw a different
// number of times they drift, and every symptom of that is downstream and
// confusing -- an attack that lands on one machine and misses on the other, or
// lands on both and stuns on only one. Comparing this value at the same decision
// on both sides says exactly WHEN they parted company, instead of inferring it
// from outcomes.
int BattleStreamState();

// The Rules stream -- a global the engine seeds at launch and draws for the
// resolve check (affliction/virtue) and its trait roll. Located at a fixed RVA
// from this build's decompile and verified by its name before use; 0/false when
// it did not verify.
int RulesStreamState();
bool SetRulesStreamState(int state);

// Force the Battle stream to a given state. Used to realign the guest with the
// host's stream immediately before applying a decision -- the same single write
// Reseed itself performs.
bool SetBattleStreamState(int state);

// The most recent seed the Battle stream was given. This is the value the host
// publishes for the guest to adopt -- four bytes, once per battle.
int LastBattleSeed();

// Applies a seed that arrived from the host after the guest had already reseeded
// -- which is the common case, since whichever instance reaches its battle first
// seeds first. Call from the frame tick; it is a no-op once applied.
void ApplyHostSeedIfPending();

} // namespace ddc
