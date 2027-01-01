// seats.cpp -- teams and seats: who commands what. See seats.h.
//
// HANDING A UNIT OVER MID-FIGHT is the one delicate part. A unit must never be
// decided on two machines, and a guest can be a decision ahead of the host
// whenever it is playing its own units -- so the host cannot simply rewrite who
// owns a guest's unit and hope the guest hears before that unit's turn. Instead:
//
//   a unit the HOST commands    the host hands it over at once, except during
//                               its own turn (nobody else can be ahead on it);
//   a unit a GUEST commands     the host asks that guest to RELEASE it. The guest
//                               releases only when it is not in that unit's turn,
//                               treats it as the host's from then on (which can
//                               only wait), and answers; the host then seats it.
//
// A guest giving away its own unit is the same release, sent unasked.

#include "append.h"
#include "seats.h"
#include "ini_gate.h"

#include <windows.h>
#include <cstdio>
#include <cstring>

#include "action.h"
#include "battle_probe.h"
#include "controller.h"
#include "game_state.h"
#include "guid_map.h"
#include "join.h"
#include "log.h"
#include "player_places.h"
#include "sync_barrier.h"
#include "trinket_sync.h"

namespace ddc {

static_assert(sizeof(SeatsMsg{}.team) == kMaxPlayers, "SeatsMsg::team must hold every player");
static_assert(sizeof(PlayerNamesMsg{}.names) / sizeof(PlayerNamesMsg{}.names[0]) == kMaxPlayers,
              "PlayerNamesMsg::names must hold every player");
namespace {

struct Entry {
    unsigned guid;      // wire guid
    uint8_t seat;
    bool is_hero;
    // Host, heroes: whose this hero IS, as the split or a pass in the panel last
    // decided. The seat follows it while that player is connected; while they are
    // away the hero is played by the host and stays theirs. A drop of a few
    // seconds used to deal the whole party out afresh -- twice, once when the
    // player went and once when they came back -- and nobody kept their heroes.
    uint8_t home;
};
Entry g_units[kMaxSeatUnits] = {};
int g_count = 0;
Team g_team[kMaxPlayers] = {Team::Heroes,     Team::Heroes,     Team::Heroes,
                            Team::Heroes,     Team::Spectators, Team::Spectators,
                            Team::Spectators, Team::Spectators};
// Host: the team each player is to be on. The same as g_team except for a player
// who is IN A FIGHT when the host moves them: that change waits for the fight to
// end (ApplyWantedTeams), so nobody's units change hands in the middle of one.
Team g_want[kMaxPlayers] = {Team::Heroes,     Team::Heroes,     Team::Heroes,
                            Team::Heroes,     Team::Spectators, Team::Spectators,
                            Team::Spectators, Team::Spectators};
bool g_dirty = false;          // host: changed since the last send
bool g_kept_taken = false;     // host: the last run's owners were looked at (TakeKeptHeroSeats)
bool g_by_hand = false;        // host: heroes passed in the panel -- no automatic re-split
int g_split_key = -1;          // host: the hero players the automatic split was made for

// Guest: units this player has released and not yet seen re-seated.
unsigned g_released[8] = {};
int g_released_count = 0;
// Guest: a release the host asked for while that unit's turn was being decided
// here (guid 0 = none).
SeatRequestMsg g_deferred_release{};

Entry* Find(unsigned guid) {
    for (int i = 0; i < g_count; ++i) {
        if (g_units[i].guid == guid) return &g_units[i];
    }
    return nullptr;
}

// away: the seat is a stand-in while the hero's own player is not connected, so
// whose hero it is does not change.
void Store(unsigned guid, uint8_t seat, bool is_hero, bool away = false) {
    if (!guid) return;
    Entry* e = Find(guid);
    if (!e) {
        // Full: the oldest hero entry is one who left the party long ago.
        if (g_count == kMaxSeatUnits) {
            int drop = 0;
            for (int i = 0; i < g_count; ++i) if (g_units[i].is_hero) { drop = i; break; }
            memmove(&g_units[drop], &g_units[drop + 1], sizeof(Entry) * (g_count - drop - 1));
            --g_count;
        }
        e = &g_units[g_count++];
        e->guid = guid;
        e->seat = kNoSeat;
        e->is_hero = is_hero;
        e->home = kNoSeat;
    }
    if (is_hero && !away) e->home = seat;
    if (e->seat == seat) return;
    e->seat = seat;
    g_dirty = true;
}

// Guest: who the host says is connected (SeatsMsg.present). Host + me until told.
uint8_t g_present = 0x03;

bool InTeam(uint8_t p, Team t) {
    return p < kMaxPlayers && PlayerPresent(p) && g_team[p] == t;
}

int TeamPlayers(Team t, uint8_t* out) {
    int n = 0;
    for (uint8_t p = 0; p < kMaxPlayers; ++p) {
        if (!PlayerPresent(p)) continue;
        if (g_team[p] == t) out[n++] = p;
    }
    return n;
}

// The wire guid of an actor in this machine's table.
unsigned WireGuid(const ActorSlot& s) {
    if (CurrentRole() != Role::Guest || s.is_hero) return s.guid;
    // A guest's monster numbers mean nothing until the guid map has paired them
    // (guid_map.h): an unpaired number may be ANOTHER creature on the host.
    // Nor does one the pairing has not reached yet: passed through raw it named
    // another creature's seat (a Farmstead wave's reinforcements, 2026-10-23).
    if (!GuidMapHasLocal(s.guid)) return 0;
    return ToWireGuid(s.guid);
}

bool Released(unsigned guid) {
    for (int i = 0; i < g_released_count; ++i) if (g_released[i] == guid) return true;
    return false;
}

// Host: is this unit's turn happening right now on the host?
bool HostTurnIs(unsigned guid) {
    if (!BattleIsLive()) return false;
    const ControllerTable& t = BattleControllers();
    const ActorSlot* cur = t.count() > 0 ? t.Current(CurrentBattle()) : nullptr;
    return cur && cur->guid == guid;
}

// Living units per player, from the fight in progress (or the party outside one).
void CountLiving(int* per_player) {
    for (int p = 0; p < kMaxPlayers; ++p) per_player[p] = 0;
    if (BattleIsLive()) {
        const ControllerTable& t = BattleControllers();
        for (int i = 0; i < t.count(); ++i) {
            const uint8_t s = ActorSeat(t.slots()[i]);
            if (s < kMaxPlayers) ++per_player[s];
        }
        return;
    }
    uintptr_t heroes[4] = {};
    const int n = RaidPartyActors(heroes, 4);
    for (int i = 0; i < n; ++i) {
        const Entry* e = Find(ActorGuid(heroes[i]));
        const uint8_t s = e ? e->seat : 0;
        if (s < kMaxPlayers) ++per_player[s];
    }
}

// Host: the Monsters-team player with the fewest living units (lowest number on
// a tie), or kGameSeat when nobody is on Monsters.
uint8_t LeastLoadedMonsterPlayer(const int* living) {
    uint8_t players[kMaxPlayers] = {};
    const int n = TeamPlayers(Team::Monsters, players);
    if (n == 0) return kGameSeat;
    uint8_t best = players[0];
    for (int i = 1; i < n; ++i) if (living[players[i]] < living[best]) best = players[i];
    return best;
}

// Host: hand a unit over, by the rules at the top of this file. Returns false
// when it has to wait (its turn, or a guest's release).
bool HandOver(unsigned guid, uint8_t to, bool is_hero, const char* why, bool away = false) {
    Entry* e = Find(guid);
    const uint8_t from = e ? e->seat : kNoSeat;
    if (from == to) return true;
    if (BattleIsLive()) {
        // After its turn -- unless nobody has it yet. A monster that acts FIRST is
        // already on its turn when the fight's first table is built; refusing left
        // it unseated, so it counted as the host's while every guest waited for the
        // host and the host waited for a player (HMM, 2026-10-04). Nobody can be
        // ahead on a unit nobody owns: every machine is waiting on it.
        // Nor on one whose player went away in the middle of its turn, unless their decision is already here: left
        // theirs, the host's game played the unit and told nobody, and the third player's fight stood still.
        const bool gone = from != kNoSeat && from < kMaxPlayers && !PlayerPresent(from) && !RemoteDecisionInHand(guid);
        if (HostTurnIs(guid) && from != kNoSeat && !gone) return false;
        if (from != kNoSeat && from != kGameSeat && from != 0 && PlayerPresent(from)) {
            // A guest commands it: ask for the release first -- ONCE. Every table
            // rebuild comes back here until it arrives; the guest answers when the
            // unit's own turn there is over (it keeps the request until then), so
            // there is nothing to ask again unless who is asked, or for whom,
            // changes, or that guest reconnects.
            static unsigned asked_guid = 0;
            static uint8_t asked_from = kNoSeat, asked_to = kNoSeat;
            static unsigned asked_conn = 0;
            if (asked_guid == guid && asked_from == from && asked_to == to &&
                asked_conn == NetConnectCount()) {
                return false;
            }
            asked_guid = guid;
            asked_from = from;
            asked_to = to;
            asked_conn = NetConnectCount();
            SeatRequestMsg m{};
            m.guid = guid;
            m.to = to;
            SendSeatRequest(m, from);
            Logf("seats: asked %s to release unit guid=%u for %s (%s)", PlayerName(from), guid,
                 PlayerName(to), why);
            return false;
        }
    }
    Store(guid, to, is_hero, away);
    Logf("seats: unit guid=%u -> %s (%s)", guid, PlayerName(to), why);
    return true;
}

// Host: the Heroes players the party is shared among -- connected now, or away
// and expected back. A player seen for the first time starts a fresh deal; a player
// dropping, or coming back, does not. One who is away stays until the host frees
// their place (player_places.h).
uint8_t g_known = 0x01;

int HeroSharers(uint8_t* out) {
    uint8_t present = 0;
    for (uint8_t p = 0; p < kMaxPlayers; ++p) {
        if (PlayerPresent(p)) present |= static_cast<uint8_t>(1u << p);
    }
    g_known |= present;
    for (uint8_t p = 1; p < kMaxPlayers; ++p) {
        if (!PlayerPresent(p) && !PlaceKept(p) && !BarrierGaveUpOn(p)) g_known &= static_cast<uint8_t>(~(1u << p));
    }
    int n = 0;
    for (uint8_t p = 0; p < kMaxPlayers; ++p) {
        if ((g_known & (1u << p)) && g_team[p] == Team::Heroes) out[n++] = p;
    }
    return n;
}

int SplitKey(const uint8_t* players, int np) {
    int key = 0;
    for (int i = 0; i < np; ++i) key = key * 5 + players[i] + 1;
    return key;
}

// Host, over its own restart: whose each hero of this party is. One line in ddcoop.ini:
// campaign slot, the players sharing the heroes (bits), passed by hand, then guid:player.
void KeepHeroSeats(const uintptr_t* heroes, int n) {
    char line[256];
    int at = sprintf_s(line, "%d %u %d", CurrentCampaignSlot(), g_known, g_by_hand ? 1 : 0);
    for (int i = 0; i < n; ++i) {
        const Entry* e = Find(ActorGuid(heroes[i]));
        if (e && e->home != kNoSeat) at = AppendF(line, sizeof(line), at, " %u:%u", e->guid, e->home);
    }
    KeepHeroes(line);
}

// The first party this game sees after its start. Taken over only if it is the same campaign
// slot and every hero is in the line: any other party is dealt afresh.
void TakeKeptHeroSeats(const uintptr_t* heroes, int n) {
    char line[256] = {};
    ReadKeptHeroes(line, sizeof(line));
    int slot = -1, by_hand = 0, at = 0;
    unsigned known = 0;
    if (sscanf_s(line, "%d %u %d%n", &slot, &known, &by_hand, &at) != 3 || slot < 0 ||
        slot != CurrentCampaignSlot()) return;
    uint8_t home[4] = {kNoSeat, kNoSeat, kNoSeat, kNoSeat};
    unsigned guid = 0, player = 0;
    int used = 0;
    for (const char* c = line + at; sscanf_s(c, " %u:%u%n", &guid, &player, &used) == 2; c += used) {
        for (int i = 0; i < n; ++i) {
            if (ActorGuid(heroes[i]) == guid && player < kMaxPlayers) home[i] = static_cast<uint8_t>(player);
        }
    }
    for (int i = 0; i < n; ++i) if (home[i] == kNoSeat || Find(ActorGuid(heroes[i]))) return;
    for (int i = 0; i < n && g_count < kMaxSeatUnits; ++i) {
        g_units[g_count++] = Entry{ActorGuid(heroes[i]), kNoSeat, true, home[i]};
    }
    g_known |= static_cast<uint8_t>(known);
    g_by_hand = by_hand != 0;
    uint8_t players[kMaxPlayers] = {};
    const int np = HeroSharers(players);
    g_split_key = SplitKey(players, np);        // as dealt: not dealt again
    Logf("seats: the heroes are whose they were before this game was started again");
}

// Host, outside fights: the party, split evenly among the Heroes team in party
// order, until the host passes a hero by hand.
void SeatParty() {
    uintptr_t heroes[4] = {};
    const int n = RaidPartyActors(heroes, 4);
    if (n == 0) return;
    if (!g_kept_taken) {
        g_kept_taken = true;
        TakeKeptHeroSeats(heroes, n);
    }
    uint8_t players[kMaxPlayers] = {};
    int np = HeroSharers(players);
    if (np == 0) { players[0] = 0; np = 1; }    // nobody on Heroes: the host keeps them
    const int key = SplitKey(players, np);
    const bool resplit = !g_by_hand && key != g_split_key;
    for (int i = 0; i < n; ++i) {
        const unsigned guid = ActorGuid(heroes[i]);
        Entry* e = Find(guid);
        // Whose hero it is: as dealt or passed before, unless the deal is being
        // made afresh or that player no longer shares the heroes.
        bool home_shares = false;
        if (e && e->home != kNoSeat) {
            for (int k = 0; k < np; ++k) if (players[k] == e->home) home_shares = true;
        }
        const uint8_t home = (resplit || !home_shares) ? players[i * np / 4] : e->home;
        // Who plays it now: its own player, or the host while they are away.
        const bool away = !PlayerPresent(home);
        const uint8_t want = away ? 0 : home;
        if (e && e->seat == want && e->home == home) continue;
        if (!e || e->seat != want) {
            char name[48] = {};
            ActorName(heroes[i], name, sizeof(name));
            char why[112] = {};
            if (away) {
                sprintf_s(why, sizeof(why), "%s, party slot %d -- %s is away and gets it back "
                          "on return", name[0] ? name : "?", i + 1, PlayerName(home));
            } else {
                sprintf_s(why, sizeof(why), "%s, party slot %d", name[0] ? name : "?", i + 1);
            }
            HandOver(guid, want, true, why, away);
        }
        e = Find(guid);
        if (e) e->home = home;
    }
    g_split_key = key;
}

void SaveTeams() {
    char ini[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, ini, sizeof(ini));
    char* slash = strrchr(ini, '\\');
    if (slash) slash[1] = 0;
    strcat_s(ini, "ddcoop.ini");
    // What the host has chosen, including a change still waiting for the fight
    // to end: a game started again begins with it.
    char teams[kMaxPlayers + 1] = {};
    for (int p = 0; p < kMaxPlayers; ++p) teams[p] = "HMS"[static_cast<int>(g_want[p])];
    WritePrivateProfileStringA("coop", "teams", teams, ini);
}

} // namespace

const char* TeamName(Team t) {
    switch (t) {
    case Team::Heroes:   return "Heroes";
    case Team::Monsters: return "Monsters";
    default:             return "Spectators";
    }
}

uint8_t MyPlayer() { return NetMyPlayer(); }

bool PlayerPresent(uint8_t p) {
    if (p >= kMaxPlayers) return false;
    if (p == MyPlayer()) return true;
    if (CurrentRole() == Role::Host) return NetPlayerConnected(p) && !BarrierGaveUpOn(p);
    if (!NetPeerConnected()) return false;           // the host is gone, so is everyone
    return (g_present & (1u << p)) != 0;
}

int PlayerCount() {
    int n = 0;
    for (uint8_t p = 0; p < kMaxPlayers; ++p) if (PlayerPresent(p)) ++n;
    return n;
}

const char* PlayerName(uint8_t seat) {
    switch (seat) {
    case 0:         return "Host";
    case 1:         return "Player 2";
    case 2:         return "Player 3";
    case 3:         return "Player 4";
    case 4:         return "Player 5";
    case 5:         return "Player 6";
    case 6:         return "Player 7";
    case 7:         return "Player 8";
    case kGameSeat: return "The game";
    default:        return "nobody";
    }
}

Team PlayerTeam(uint8_t player) {
    return player < kMaxPlayers ? g_team[player] : Team::Spectators;
}

Team PlayerTeamWanted(uint8_t player) {
    if (player >= kMaxPlayers) return Team::Spectators;
    return CurrentRole() == Role::Host ? g_want[player] : g_team[player];
}

bool MonstersPlayedByGame() {
    uint8_t players[kMaxPlayers] = {};
    return TeamPlayers(Team::Monsters, players) == 0;
}

bool IControlMonsters() {
    return CurrentRole() == Role::Guest && g_team[MyPlayer()] == Team::Monsters;
}

uint8_t SeatOfWireGuid(unsigned wire_guid) {
    const Entry* e = wire_guid ? Find(wire_guid) : nullptr;
    return e ? e->seat : kNoSeat;
}

uint8_t ActorSeat(const ActorSlot& slot) {
    const unsigned wire = WireGuid(slot);
    if (CurrentRole() == Role::Guest && Released(wire)) return 0;
    const Entry* e = wire ? Find(wire) : nullptr;
    if (e && e->seat != kNoSeat) return e->seat;
    // No seat recorded. A monster with nobody on Monsters is the game's; any
    // other unknown is the host's, which on a guest can only wait.
    if (!slot.is_hero && MonstersPlayedByGame()) return kGameSeat;
    return 0;
}

bool SeatConnected(const ActorSlot& slot) {
    const uint8_t seat = ActorSeat(slot);
    if (CurrentRole() == Role::Host && seat >= 1 && seat < kMaxPlayers) {
        return PlayerPresent(seat);
    }
    return NetPeerConnected();
}

bool SeatInBattle(const ActorSlot& slot) {
    const uint8_t seat = ActorSeat(slot);
    if (CurrentRole() == Role::Host && seat >= 1 && seat < kMaxPlayers) {
        return NetPlayerInBattle(seat);
    }
    return PeerInBattle();
}

// AN OLD REPORT IS NOT AN ABSENCE. A turn used to be played by the game's AI
// unless its owner had already said "in a fight". Over a slow connection, or from a slow PC,
// that word is still on its way when the first turn comes: the host played the guest's hero
// itself, the guest's own move arrived later, and the fights had parted. The report only
// proves the owner is not coming when it is the last word -- nothing in flight either way.
bool SeatMayAnswer(const ActorSlot& slot) {
    if (SeatInBattle(slot)) return true;
    if (!SeatConnected(slot)) return false;
    GameStateMsg r{};
    uint8_t owner = kNetAllPlayers;
    if (!SeatGameState(slot, &r, &owner)) return false;
    if (!r.following || r.state != 8) return false;      // at its menu, or loading (the barrier's business)
    return r.arriving || !NetLinkQuiet(owner == kNetAllPlayers ? 0 : owner);
}

bool SeatGameState(const ActorSlot& slot, GameStateMsg* out, uint8_t* owner) {
    const uint8_t seat = ActorSeat(slot);
    if (CurrentRole() == Role::Host && seat >= 1 && seat < kMaxPlayers) {
        if (owner) *owner = seat;
        return PlayerGameState(seat, out);
    }
    if (owner) *owner = kNetAllPlayers;
    return PeerGameState(out);
}

void SeatFight(const ActorSlot* slots, int count) {
    if (CurrentRole() != Role::Host || !slots) return;
    int living[kMaxPlayers] = {};
    for (int i = 0; i < count; ++i) {
        const uint8_t s = ActorSeat(slots[i]);
        if (s < kMaxPlayers) ++living[s];
    }
    for (int i = 0; i < count; ++i) {
        const ActorSlot& a = slots[i];
        if (!a.guid) continue;
        const Entry* e = Find(a.guid);
        if (a.is_hero) {
            if (!e) {
                // A CAMPAIGN LOADED STRAIGHT INTO A FIGHT has never had its party
                // dealt: the deal is made outside fights (PollSeats), and there was
                // no "outside" yet. Every hero then came here as "a hero nobody
                // had" and went to the host -- the other Heroes players had nothing
                // to play (hand test 2026-10-10 16:19). Nobody owns a hero yet, so
                // nothing changes hands: deal the party now, as it would have been.
                bool any_hero = false;
                for (int k = 0; k < g_count; ++k) any_hero = any_hero || g_units[k].is_hero;
                if (!any_hero) SeatParty();
                if (!Find(a.guid)) HandOver(a.guid, 0, true, "a hero nobody had");
            } else if (e->seat != kNoSeat && e->seat != 0 && !InTeam(e->seat, Team::Heroes)) {
                // Its player is gone. Still on the Heroes team: they dropped, the
                // host plays it and it is theirs again when they are back. Moved
                // off the team by the host: it is dealt again after the fight.
                const bool away = e->seat < kMaxPlayers && g_team[e->seat] == Team::Heroes;
                HandOver(a.guid, 0, true,
                         away ? "its player is away -- theirs again on return"
                              : "its player left the Heroes team", away);
            } else if (e->seat == 0 && e->home != kNoSeat && e->home != 0 &&
                       InTeam(e->home, Team::Heroes)) {
                HandOver(a.guid, e->home, true, "its player is back");
            }
            continue;
        }
        // A monster: new in this fight (or just spawned), or stranded.
        const bool game = MonstersPlayedByGame();
        const bool seated = e && (game ? e->seat == kGameSeat : InTeam(e->seat, Team::Monsters));
        if (seated) continue;
        // DEVELOPER TEST ONLY ([diag] test_seat_on_turn=1): seat each monster only
        // when its own turn comes -- the path a monster that opens the fight takes,
        // which initiative decides and a test cannot otherwise ask for.
        {
            static int seat_on_turn = -1;
            if (seat_on_turn < 0) {
                char ini[MAX_PATH] = {};
                GetModuleFileNameA(nullptr, ini, sizeof(ini));
                char* slash = strrchr(ini, '\\');
                if (slash) slash[1] = 0;
                strcat_s(ini, "ddcoop.ini");
                seat_on_turn = static_cast<int>(
                    DdcIniInt("diag", "test_seat_on_turn", 0, ini));
                if (seat_on_turn) {
                    Logf("seats: DEVELOPER TEST -- each monster is seated on its own turn");
                }
            }
            if (seat_on_turn > 0 && !e && !HostTurnIs(a.guid)) continue;
        }
        const uint8_t to = LeastLoadedMonsterPlayer(living);
        char why[80] = {};
        sprintf_s(why, sizeof(why), "%s",
                  !e ? a.name
                     : to == kGameSeat ? "its player left the Monsters team"
                                       : "the game played it while no Monsters player was here");
        if (HandOver(a.guid, to, false, why) && to < kMaxPlayers) {
            ++living[to];
            if (e && e->seat < kMaxPlayers && living[e->seat] > 0) --living[e->seat];
        }
    }
}

void SeatsBattleOver() {
    // Monsters belong to one fight; the next numbers its own afresh.
    int w = 0;
    for (int i = 0; i < g_count; ++i) if (g_units[i].is_hero) g_units[w++] = g_units[i];
    g_count = w;
    g_released_count = 0;
}

void LoadSeatSettings(const char* teams, const char* monsters_setting) {
    for (int p = 0; p < kMaxPlayers; ++p) {
        g_team[p] = p < kStartingPlayers ? Team::Heroes : Team::Spectators;
    }
    if (teams && teams[0]) {
        for (int p = 0; p < kMaxPlayers && teams[p]; ++p) {
            const char c = teams[p];
            g_team[p] = (c == 'M' || c == 'm') ? Team::Monsters
                      : (c == 'S' || c == 's') ? Team::Spectators : Team::Heroes;
        }
    } else if (monsters_setting && _stricmp(monsters_setting, "player") == 0) {
        g_team[1] = Team::Monsters;
    }
    if (g_team[0] == Team::Monsters) g_team[0] = Team::Heroes;   // see seats.h
    for (int p = 0; p < kMaxPlayers; ++p) g_want[p] = g_team[p];
    char line[512];
    int n = snprintf(line, sizeof line, "seats: teams --");
    for (int p = 0; p < kMaxPlayers && n > 0 && n < (int)sizeof line; ++p)
        n = AppendF(line, sizeof(line), n, "%s %s %s", p ? "," : "",
                      PlayerName((uint8_t)p), TeamName(g_team[p]));
    Logf("%s", line);
}

namespace {

// Host: put the players on the teams the host chose. A player who is not here
// has no units to change hands, so theirs applies at once -- the host can set the
// whole table before anyone joins. A player who is here changes between fights.
void ApplyWantedTeams() {
    const bool fight = BattleIsLive();
    bool changed = false;
    for (uint8_t p = 0; p < kMaxPlayers; ++p) {
        if (g_want[p] == g_team[p]) continue;
        if (fight && PlayerPresent(p)) continue;
        g_team[p] = g_want[p];
        changed = true;
        Logf("seats: the host put %s on %s", PlayerName(p), TeamName(g_team[p]));
    }
    if (!changed) return;
    g_dirty = true;
    g_by_hand = false;      // the heroes are re-split around the new teams
}

} // namespace

void PollSeats() {
    // Guest: a release the host asked for during that unit's own turn here is
    // given as soon as the turn is over.
    if (CurrentRole() == Role::Guest && g_deferred_release.guid) {
        const SeatRequestMsg m = g_deferred_release;
        g_deferred_release = SeatRequestMsg{};
        OnPeerSeatRequest(m);              // keeps it again if the turn is still on
    }
    if (CurrentRole() != Role::Host) return;
    ApplyWantedTeams();
    const int state = CurrentGameState();
    if ((state == 8 || state == 18 || state == 19) && !BattleIsLive()) SeatParty();
    if (g_kept_taken) {            // in a fight too: a hero may be passed there
        uintptr_t heroes[4] = {};
        const int n = RaidPartyActors(heroes, 4);
        if (n > 0) KeepHeroSeats(heroes, n);
    }

    // DEVELOPER TEST ONLY ([diag] test_pass_unit=N): at decision N of each fight
    // the host passes the first of Player 2's heroes on, through the same call
    // as the panel -- the release handshake, mid-fight, with no clicks.
    {
        static int test_pass = -1;
        static unsigned long done_at = 0;
        if (test_pass < 0) {
            char ini[MAX_PATH] = {};
            GetModuleFileNameA(nullptr, ini, sizeof(ini));
            char* slash = strrchr(ini, '\\');
            if (slash) slash[1] = 0;
            strcat_s(ini, "ddcoop.ini");
            test_pass = static_cast<int>(DdcIniInt("diag", "test_pass_unit", 0, ini));
        }
        if (!BattleIsLive()) done_at = 0;
        if (test_pass > 0 && BattleIsLive() && !done_at &&
            DecisionClock() >= static_cast<unsigned long>(test_pass)) {
            for (int i = 0; i < g_count; ++i) {
                if (g_units[i].is_hero && g_units[i].seat == 1) {
                    Logf("seats: DEVELOPER TEST -- passing hero guid=%u on at decision %lu",
                         g_units[i].guid, DecisionClock());
                    PassUnit(g_units[i].guid);
                    break;
                }
            }
            done_at = DecisionClock();
        }
    }

    // DEVELOPER TEST ONLY ([diag] test_move_player=P, test_move_at=N): at decision N
    // of the first fight the host clicks player P's name in the Teams panel, once
    // -- the same call as the panel, with no clicks.
    {
        static int move_player = -1, move_at = 0;
        static bool moved = false;
        if (move_player < 0) {
            char ini[MAX_PATH] = {};
            GetModuleFileNameA(nullptr, ini, sizeof(ini));
            char* slash = strrchr(ini, '\\');
            if (slash) slash[1] = 0;
            strcat_s(ini, "ddcoop.ini");
            move_player = static_cast<int>(DdcIniInt("diag", "test_move_player", 0, ini));
            move_at = static_cast<int>(DdcIniInt("diag", "test_move_at", 1, ini));
        }
        if (move_player > 0 && move_player < kMaxPlayers && !moved && BattleIsLive() &&
            DecisionClock() >= static_cast<unsigned long>(move_at)) {
            moved = true;
            Logf("seats: DEVELOPER TEST -- the host clicks %s in the Teams panel at decision %lu",
                 PlayerName(static_cast<uint8_t>(move_player)), DecisionClock());
            CyclePlayerTeam(static_cast<uint8_t>(move_player));
        }
    }

    // A new guest, or one gone, changes who is present -- everyone must hear.
    static unsigned seen_connects = 0;
    static uint8_t seen_present = 0;
    uint8_t present = 0;
    for (uint8_t p = 0; p < kMaxPlayers; ++p) if (PlayerPresent(p)) present |= 1u << p;
    // ...and so must a player who has just RELOADED the fight without leaving
    // (FIX DESYNC, or the reload a stalled turn asks for): its game forgot every
    // monster's player with the fight it left (SeatsBattleOver), nothing has
    // changed here to send, and a Monsters player back in the fight took all its
    // own monsters for the host's. The end of a hold for a loading
    // player is that moment.
    static bool was_holding = false;
    const bool holding = BarrierHolding();
    const bool arrived = was_holding && !holding;
    was_holding = holding;
    const bool fresh = NetConnectCount() != seen_connects || present != seen_present || arrived;
    // Somebody went away in a fight: what they played changes hands now, not at the next turn.
    if (BattleIsLive() && (seen_present & ~present)) RebuildBattleControllers();
    seen_connects = NetConnectCount();
    seen_present = present;
    if (!NetPeerConnected()) return;
    // On change and on every new connection (a guest must know its team before
    // its first fight). It was also repeated every 10 s; the connection delivers
    // what is sent, so there is nothing a repeat could add.
    if (!g_dirty && !fresh) return;
    SeatsMsg m{};
    for (int p = 0; p < kMaxPlayers; ++p) m.team[p] = static_cast<uint8_t>(g_team[p]);
    m.count = static_cast<uint8_t>(g_count);
    m.present = present;
    for (int i = 0; i < g_count; ++i) {
        m.units[i].guid = g_units[i].guid;
        m.units[i].seat = g_units[i].seat;
        m.units[i].is_hero = g_units[i].is_hero ? 1 : 0;
    }
    SendSeats(m);
    g_dirty = false;
}

void OnPeerSeats(const SeatsMsg& m) {
    if (CurrentRole() != Role::Guest) return;
    if (m.present != g_present) {
        Logf("seats: players connected now -- %s%s%s%s", (m.present & 1) ? "Host " : "",
             (m.present & 2) ? "Player2 " : "", (m.present & 4) ? "Player3 " : "",
             (m.present & 8) ? "Player4" : "");
        g_present = m.present;
    }
    for (int p = 0; p < kMaxPlayers; ++p) {
        const Team t = static_cast<Team>(m.team[p] <= 2 ? m.team[p] : 2);
        if (g_team[p] != t) {
            Logf("seats: the host puts %s on %s%s", PlayerName(static_cast<uint8_t>(p)),
                 TeamName(t), p == MyPlayer() ? " (you)" : "");
            g_team[p] = t;
        }
    }
    const int n = m.count > kMaxSeatUnits ? kMaxSeatUnits : m.count;
    // The table is the whole truth: rebuild it rather than merge, so a monster
    // seat from a finished fight cannot linger.
    g_count = 0;
    for (int i = 0; i < n; ++i) {
        const unsigned guid = m.units[i].guid;
        Store(guid, m.units[i].seat, m.units[i].is_hero != 0);
        // A released unit stays the host's until its new seat arrives.
        for (int k = 0; k < g_released_count; ++k) {
            if (g_released[k] == guid && m.units[i].seat != MyPlayer()) {
                g_released[k] = g_released[--g_released_count];
                break;
            }
        }
    }
    g_dirty = false;
    // Self-healing: a turn this machine is waiting on may have just become its
    // own (a spawned monster, a granted hero), or stopped being.
    if (BattleIsLive()) RebuildBattleControllers();
}

// GUEST: the host asks this player to release a unit. HOST: a guest released one
// (asked or not) and names who should get it.
void OnPeerSeatRequest(const SeatRequestMsg& m) {
    if (CurrentRole() == Role::Guest) {
        // Never while that unit's turn is being decided here: kept, and given as
        // soon as that turn is over (PollSeats). The host asks once.
        if (BattleIsLive()) {
            const ControllerTable& t = BattleControllers();
            const ActorSlot* cur = t.count() > 0 ? t.Current(CurrentBattle()) : nullptr;
            if (cur && WireGuid(*cur) == m.guid) {
                if (g_deferred_release.guid != m.guid) {
                    Logf("seats: the host asked for unit guid=%u during its turn here -- "
                         "after it", m.guid);
                }
                g_deferred_release = m;
                return;
            }
        }
        if (g_released_count < 8 && !Released(m.guid)) g_released[g_released_count++] = m.guid;
        SendSeatRequest(m);
        if (BattleIsLive()) RebuildBattleControllers();
        Logf("seats: released unit guid=%u for %s", m.guid, PlayerName(m.to));
        return;
    }
    if (CurrentRole() != Role::Host) return;
    const Entry* e = Find(m.guid);
    // Only its own guest may release it.
    if (!e || e->seat == 0 || e->seat >= kMaxPlayers || e->seat != NetCurrentPlayer()) return;
    const Team want = e->is_hero ? Team::Heroes : Team::Monsters;
    const bool is_hero = e->is_hero;
    uint8_t to = m.to;
    if (!(to < kMaxPlayers && InTeam(to, want))) {
        // The named player cannot take it (left the team since): heroes go to
        // the host, monsters to whoever on Monsters has the fewest.
        int living[kMaxPlayers] = {};
        CountLiving(living);
        to = is_hero ? 0 : LeastLoadedMonsterPlayer(living);
    }
    const uint8_t from = e->seat;
    Store(m.guid, to, is_hero);
    if (is_hero) g_by_hand = true;
    Logf("seats: %s released unit guid=%u -- now %s's", PlayerName(from), m.guid,
         PlayerName(to));
}

int SeatUnitRows(UnitRow* out, int cap) {
    int n = 0;
    uintptr_t heroes[4] = {};
    const int nh = RaidPartyActors(heroes, 4);
    const ControllerTable& t = BattleControllers();
    const bool live = BattleIsLive() && t.count() > 0;
    for (int i = 0; i < nh && n < cap; ++i) {
        UnitRow& r = out[n];
        r.wire_guid = ActorGuid(heroes[i]);
        ActorName(heroes[i], r.name, sizeof(r.name));
        r.is_hero = true;
        // In a fight, a hero not in the actor array is dead.
        const ActorSlot* s = live ? t.ByActor(heroes[i]) : nullptr;
        if (live && !s) continue;
        const Entry* e = Find(r.wire_guid);
        r.seat = (e && e->seat != kNoSeat) ? e->seat : 0;
        r.changeable = !(live && CurrentRole() == Role::Host && HostTurnIs(r.wire_guid));
        ++n;
    }
    if (live) {
        for (int i = 0; i < t.count() && n < cap; ++i) {
            const ActorSlot& s = t.slots()[i];
            if (s.is_hero) continue;
            UnitRow& r = out[n];
            r.wire_guid = WireGuid(s);
            strcpy_s(r.name, s.name[0] ? s.name : "?");
            r.is_hero = false;
            r.seat = ActorSeat(s);
            r.changeable = r.seat != kGameSeat &&
                           !(CurrentRole() == Role::Host && HostTurnIs(s.guid));
            ++n;
        }
    }
    return n;
}

int LivingUnits(uint8_t player) {
    int living[kMaxPlayers] = {};
    CountLiving(living);
    return player < kMaxPlayers ? living[player] : 0;
}

bool PlayerSpectating(uint8_t player) {
    if (PlayerTeam(player) == Team::Spectators) return true;
    // Between fights a monster player has nothing yet; that is not spectating.
    if (PlayerTeam(player) == Team::Monsters && !BattleIsLive()) return false;
    return LivingUnits(player) == 0;
}

void CyclePlayerTeam(uint8_t player) {
    // Any of the four players, here or not: the host sets the table before the
    // others join, and each one arrives on the team chosen for them.
    if (CurrentRole() != Role::Host || player >= kMaxPlayers) return;
    Team next;
    if (player == 0) {
        // The host: Heroes <-> Spectators, and only with someone else on Heroes.
        int others = 0;
        for (uint8_t p = 1; p < kMaxPlayers; ++p) {
            if (PlayerPresent(p) && g_want[p] == Team::Heroes) ++others;
        }
        if (g_want[0] == Team::Heroes && others < 1) return;
        next = g_want[0] == Team::Heroes ? Team::Spectators : Team::Heroes;
    } else {
        next = static_cast<Team>((static_cast<int>(g_want[player]) + 1) % 3);
    }
    g_want[player] = next;
    SaveTeams();
    // NOT IN THE MIDDLE OF A FIGHT. Moving a player who is in one made their units
    // change hands turn by turn while every game was playing -- the one part of
    // the teams that could leave two games disagreeing about whose turn it was.
    // The change is kept and made when the fight is over (ApplyWantedTeams).
    if (BattleIsLive() && PlayerPresent(player)) {
        if (next == g_team[player]) {
            Logf("seats: %s stays on %s", PlayerName(player), TeamName(next));
        } else {
            Logf("seats: the host wants %s on %s -- they move when this fight is over",
                 PlayerName(player), TeamName(next));
        }
        return;
    }
    ApplyWantedTeams();
}

void PassUnit(unsigned wire_guid) {
    const Entry* e = Find(wire_guid);
    const bool is_hero = e ? e->is_hero : true;
    const uint8_t cur = e && e->seat != kNoSeat ? e->seat : 0;
    if (cur == kGameSeat) return;
    uint8_t mates[kMaxPlayers] = {};
    const int n = TeamPlayers(is_hero ? Team::Heroes : Team::Monsters, mates);
    if (n < 2 && !(is_hero && n >= 1 && mates[0] != cur)) return;
    int at = -1;
    for (int i = 0; i < n; ++i) if (mates[i] == cur) at = i;
    const uint8_t to = mates[(at + 1) % n];
    if (to == cur) return;
    if (CurrentRole() == Role::Host) {
        if (is_hero) g_by_hand = true;
        HandOver(wire_guid, to, is_hero, "passed in the panel");
        return;
    }
    // A guest gives away only its own units.
    if (CurrentRole() != Role::Guest || cur != MyPlayer() || !NetPeerConnected()) return;
    SeatRequestMsg m{};
    m.guid = wire_guid;
    m.to = to;
    OnPeerSeatRequest(m);      // release it here exactly as if the host had asked
}

} // namespace ddc
