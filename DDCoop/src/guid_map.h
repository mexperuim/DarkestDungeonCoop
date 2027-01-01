#pragma once
#include <cstdint>

namespace ddc {

class ControllerTable;

// MONSTER GUIDS ARE NOT THE SAME NUMBER ON BOTH MACHINES.
//
// ActionMsg::actor_guid used to be documented as "verified identical across
// processes". That was only ever verified for HEROES, whose ids come from the
// saved roster and genuinely do match. Monsters are created when a fight starts
// and numbered from a running counter, and the guest's counter is ahead of the
// host's by however many extra entities it made while loading and unloading
// campaigns to join. A live hallway fight:
//
//     slot 0  Pelagic Shaman    host 137   guest 139
//     slot 2  Pelagic Grouper   host 136   guest 138
//     slot 3  Pelagic Grouper   host 135   guest 137
//     heroes                    identical on both
//
// The damage is not that a guid goes unrecognised -- it is that it is RECOGNISED
// AS THE WRONG CREATURE. Host guid 137 is the Shaman; guest guid 137 is a
// Grouper. An action naming 137 resolves to a different monster on each machine,
// silently, with nothing failing to parse. This is the "I targeted one hero and
// the guest targeted another" desync, and it is why fights loaded from a shared
// save stay in step while fights spawned live do not.
//
// What IS the same on both machines is the battle's actor array: same actors, in
// the same order, at the same indices. So the host publishes its guid for each
// slot, the guest pairs them up by index with the name as a check, and every
// guid on the wire is in the host's numbering. The host's own mapping is the
// identity, so it pays nothing.
constexpr int kMaxMapActors = 24;

// SUMMONS ARE NOT IN THE ACTOR ARRAY UNTIL THE NEXT ROUND (2026-10-24, the
// Necromancer Apprentice). The actor array is the round's turn order; a Bone
// Soldier raised mid-round sits only in the monster party (Battle+0x38) until
// the round ends, so the line-up above never paired it. The host's guid for it
// (424) then reached the guests unpaired, and 424 on the guests was the
// Necromancer: Reynauld hit the Bone Soldier on the host and the boss on both
// guests. The living monsters held only in the party are published too, at this
// index plus their order among those -- the same on every machine, because every
// machine raised them with the same dice.
constexpr int32_t kPartyIndexBase = 1000;

#pragma pack(push, 1)
struct GuidMapMsg {
    uint8_t  count;
    uint8_t  pad[3];
    struct Entry {
        int32_t  index;      // position in the battle actor array
        uint32_t guid;       // the HOST's guid for that position
        uint32_t name_hash;  // so a pairing can be refused instead of guessed
    } e[kMaxMapActors];
};
#pragma pack(pop)

uint32_t GuidMapNameHash(const char* name);

// Both sides, after every controller-table build.
void GuidMapObserveLocal(const ControllerTable& t);

// Host only, and only when the line-up has changed. No-op on the guest.
void GuidMapSendIfHost(const ControllerTable& t);

// Guest only: adopt the host's numbering.
void GuidMapOnWire(const GuidMapMsg& m);
void GuidMapCheckAtTurnStart(unsigned turn_start);

// local numbering -> the host's, and back. Identity on the host, and identity
// for anything unmapped, so an untranslatable guid travels unchanged and fails
// loudly at the far end rather than being turned into a different actor.
uint32_t ToWireGuid(uint32_t local);
uint32_t FromWireGuid(uint32_t wire);

// Guest only: pair the monsters the host published from its party (summons
// raised this round) with ours, reading our party now. Called before a decision
// is played: our summon may have happened after the host's map arrived.
void GuidMapRefreshParty();

// A fight is over; the next one renumbers.
void GuidMapClear();

// For the panel and the log.
int GuidMapPairs();

// This guest's own guid has been paired with the host's in this fight.
bool GuidMapHasLocal(uint32_t local);

} // namespace ddc
