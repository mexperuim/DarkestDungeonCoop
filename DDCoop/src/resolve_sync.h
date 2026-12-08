#pragma once

namespace ddc {

class Resolver;
struct ResolveRngMsg;

// In a fight, every machine rolls a hero's resolve check (affliction or virtue)
// from the host's dice. See resolve_sync.cpp for why.
bool InstallResolveSync(const Resolver& res, int enabled);
void OnPeerResolveRng(const ResolveRngMsg& m);
void ResolveSyncBattleOver();

} // namespace ddc
