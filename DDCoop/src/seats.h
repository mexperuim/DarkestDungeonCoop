#pragma once
#include <cstdint>

#include "net.h"

namespace ddc {

struct ActorSlot;

// TEAMS AND SEATS: who commands what. One mod, every mix.
//
// The host puts each player in one of three teams, in the co-op panel:
//
//   Heroes      the party is split evenly among them (2: 2+2, 3: 2+1+1, 4: 1 each)
//   Monsters    each fight's monsters are split evenly among them; with nobody
//               here, the game plays the monsters (co-op PvE)
//   Spectators  watch
//
// PvP as the mod always played it is: host on Heroes, Player 2 on Monsters.
//
// A player whose team has no living unit for them SPECTATES until it does: two
// monster players against a lone boss, or a hero player whose heroes have died.
// A monster that spawns mid-fight goes to the monster player with the fewest
// living units (a spectating one first); the next fight splits everyone again.
// The host can pass any unit to a teammate, and a player can give one of their
// own units to a teammate -- a request the host applies.
//
// THE HOST DECIDES, everyone else is told. Every machine must agree on every
// unit's owner when that unit's turn comes: disagreeing, two machines wait for
// each other or two decide -- a deadlock or a desync. So there is one authority,
// and a guest that does not know a unit's seat treats it as the host's, which
// can only wait, never decide wrongly. Mid-fight a unit never changes hands on
// its own turn or the turn after: a guest can be one decision ahead of the host,
// and a hand-over it had not heard of yet would have two machines deciding.
//
// Seats are keyed by the WIRE guid -- the host's numbering. Hero guids are the
// same everywhere; monster guids are not (guid_map.h), so guests translate.
//
// Only a GUEST can join Monsters: the monster player's UI (command panel,
// monster sheet) is installed on guests only.
//
// Player numbers come from the transport: the host is 0, each guest the number
// the host assigned it (net.h PlayerAssign). Numbers can have gaps -- Player 2
// may leave while Player 3 stays -- so ask PlayerPresent, not PlayerCount.
// Up to 8 players (2026-12-06, user: "any additional players can go into
// spectators ... keep growing it until it hits 8"). Send masks are 8 bits: one
// per player number 0..7. Players 1-3 start on Heroes, 4-7 on Spectators (there
// are only four heroes); the host can move anyone.
constexpr uint8_t kMaxPlayers = 8;
constexpr uint8_t kStartingPlayers = 4;   // places shown before anyone joins
constexpr uint8_t kNoSeat = 0xFF;
constexpr uint8_t kGameSeat = 0xFE;

enum class Team : uint8_t { Heroes = 0, Monsters = 1, Spectators = 2 };
const char* TeamName(Team t);

uint8_t MyPlayer();                 // host 0, a guest what the host assigned
bool PlayerPresent(uint8_t player); // connected right now (host: from the sockets)
int PlayerCount();                  // players present, this one included
const char* PlayerName(uint8_t seat);
Team PlayerTeam(uint8_t player);

bool MonstersPlayedByGame();        // nobody in the session is on Monsters
bool IControlMonsters();            // this player is on Monsters (its UI is live)

// The player who commands this actor -- a player number, or kGameSeat for a
// monster the game plays. Never kNoSeat: unknown is the host's.
uint8_t ActorSeat(const ActorSlot& slot);
// The seat recorded for a unit by its wire guid; kNoSeat when none is recorded (host: the
// authority -- a guest may only send moves for units whose seat is its own player).
uint8_t SeatOfWireGuid(unsigned wire_guid);
// Can this actor's OWNER answer for it right now? The host asks that guest's own
// connection and position; a guest only hears the host, so it asks about the host
// (who relays every other guest's decisions). With several guests, "any guest is
// in the fight" let the host wait on a guest that had left it.
bool SeatConnected(const ActorSlot& slot);
bool SeatInBattle(const ActorSlot& slot);
// In the fight, or possibly on its way into it: its turns are waited for. False only when
// that is ruled out (then the turn is decided here).
bool SeatMayAnswer(const ActorSlot& slot);
// What that owner last said about its game (which fight action it is on), and who
// it is -- *owner is a player number on the host, kNetAllPlayers on a guest, which
// only ever hears the host. With several guests, "the first guest's state" said
// nothing about a fight that had stalled on another guest's unit.
bool SeatGameState(const ActorSlot& slot, GameStateMsg* out, uint8_t* owner);

// Host, called by ControllerTable::Build before it assigns controllers: seats
// every unit in the fight that has none, or whose owner has left its team.
void SeatFight(const ActorSlot* slots, int count);
// Both sides, at battle over: monster seats belong to one fight.
void SeatsBattleOver();

// Startup: the host's last team layout, from [coop] teams ("HM" = host on
// Heroes, Player 2 on Monsters). An old [coop] monsters=player means "HM".
void LoadSeatSettings(const char* teams, const char* monsters_setting);

// Frame poll. Host: seats the party outside fights and sends the table on
// change, on every new connection and every 10 s.
void PollSeats();
void OnPeerSeats(const SeatsMsg& m);
void OnPeerSeatRequest(const SeatRequestMsg& m);

// THE PANEL (overlay.cpp, "Teams").
struct UnitRow {
    unsigned wire_guid;
    char name[48];
    bool is_hero;
    uint8_t seat;
    bool changeable;    // may change hands right now
};
// Heroes (the raid party), then -- during a fight -- the living monsters.
int SeatUnitRows(UnitRow* out, int cap);
int LivingUnits(uint8_t player);
bool PlayerSpectating(uint8_t player);
// Host only: Heroes -> Monsters -> Spectators (the host: Heroes <-> Spectators).
// Works for a player who has not joined yet. A player who is in a fight moves
// when that fight is over; until then PlayerTeamWanted differs from PlayerTeam.
void CyclePlayerTeam(uint8_t player);
Team PlayerTeamWanted(uint8_t player);
// Host: hand the unit to the next teammate. Guest: ask the host to hand one of
// this player's own units to the next teammate.
void PassUnit(unsigned wire_guid);

} // namespace ddc
