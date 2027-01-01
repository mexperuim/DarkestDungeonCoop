#pragma once
#include <cstdint>

namespace ddc {

class Resolver;
struct TrinketStateMsg;

// Trinkets changed mid-dungeon.
//
// A trinket equipped on the host between re-syncs never reached the guest, so the
// same rolls produced different fights: heals one point apart, and a stun that
// landed on one machine only -- after which the two sides were on different turns
// for good.
//
// A hero's trinkets are item records in Hero+0x1210's inventory (vector at
// +0x1218, 0x5A8 bytes each): type string at +0x04 ("trinket"), name at +0x48,
// and the name's hash -- the trinket id -- at +0x88. Hero::SwapTrinket (rva
// 0x5D3590) replaces the trinket with one id by the library trinket with another
// and reapplies trinket buffs. So the host reports each hero's ids, and the guest
// swaps whatever differs with the engine's own function.
bool InstallTrinketSync(const Resolver& res, int enabled);
void PollTrinketSync();

// The raid party's Hero objects, in the Raid's own order (Raid+0x08 vector).
// 0 outside a raid.
int RaidPartyActors(uintptr_t* out, int cap);
void OnPeerTrinketState(const TrinketStateMsg& m);

// Each hero's HP and stress (Hero+0x128C, the float Hero::Save writes as
// "m_Stress"), host to guest, outside fights. Polled with the trinkets.
struct PartyStateMsg;
void OnPeerPartyState(const PartyStateMsg& m);
// Host: send it now, not at the next look (a hero just broke down).
void SendPartyNow();
// Guest: what has arrived goes in before the host's fight starts here.
void ApplyPartyBeforeFight();

} // namespace ddc
