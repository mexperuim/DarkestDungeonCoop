#pragma once

namespace ddc {

class Resolver;
struct RoundRngMsg;

// Every machine rolls each round's initiative from the host's dice. See
// initiative_sync.cpp for why. wait_ms bounds how long a guest that reached the
// roll first waits for the host's dice.
bool InstallInitiativeSync(const Resolver& res, int enabled);
void OnPeerRoundRng(const RoundRngMsg& m);
void InitiativeSyncBattleOver();

} // namespace ddc
