#pragma once
#include <cstdint>

namespace ddc {

class Resolver;
struct ResolveRngMsg;

// In a fight, every machine rolls a hero's resolve check (affliction or virtue)
// from the host's dice. See resolve_sync.cpp for why.
bool InstallResolveSync(const Resolver& res, int enabled);
void OnPeerResolveRng(const ResolveRngMsg& m);
void ResolveSyncBattleOver();

// Guest, outside a fight: this hero becomes what the host's became, the engine's own way -- its
// stress goes to 100 here too and the check gives the host's result, so this game shows it and
// adds the bonuses and penalties itself. False: not done (the caller loads the host's save).
bool BreakAsOnHost(uintptr_t hero, int affliction, int virtue, int trait);
// Is this hero waiting for that, or one being shown right now?
bool BreakIsQueued(uintptr_t hero);

} // namespace ddc
