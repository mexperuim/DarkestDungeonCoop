// turn_dice_sync.cpp -- every machine rolls a turn's start (bleed, blight, and the death roll of a
// hero at Death's Door) from the host's dice.
//
// WHY. A decision carries the deciding machine's dice and the round's initiative is rolled from the
// host's (initiative_sync.cpp), but a TURN'S START sits outside both: bs_before_turn_DOT ticks the
// actor's bleed and blight, and bs_before_turn_DOT_check_for_death rolls the death blow for a hero
// at Death's Door. Rolled from each machine's own dice, a hero can die on one game and live on
// another.
//
// HOW. The battle poll (battle_probe.cpp PollBattleState) runs once per logic tick BEFORE the
// engine's update, and sees every step of a turn's start. When it first sees bs_before_turn_DOT,
// the engine has not run it yet: the host sends both dice streams (Battle and Rules) there, and
// each guest waits for them -- pumping the network, bounded the way the initiative wait is -- and
// adopts them before its engine ticks. The same stream writes the decision path makes, at one more
// point the engine reads them. Keyed by (decision clock, turn starts since that decision), which
// every machine agrees on.

#include "turn_dice_sync.h"

#include <windows.h>
#include <cstring>

#include "action.h"
#include "battle_probe.h"
#include "guid_map.h"
#include "log.h"
#include "net.h"
#include "rng_probe.h"

namespace ddc {
namespace {

unsigned long g_sub_clock = ~0ul;
uint32_t g_sub = 0;

constexpr int kKeep = 8;
TurnDiceMsg g_got[kKeep] = {};
bool g_got_live[kKeep] = {};
unsigned g_got_no[kKeep] = {};         // its place among all that came
unsigned g_came = 0;
TurnDiceMsg g_newest = {};             // host: the last ones sent in this fight
bool g_have_newest = false;
// Guest: the ones that came with the last save, kept through the load (the ones above are dropped with
// the fight that is left). Apart from all others: the host plays on as soon as this game is back, and
// its next turn's dice are often here before this game starts the turn it loaded.
TurnDiceMsg g_with_save = {};
bool g_have_with_save = false;
bool g_taken_over = false;
// Guest: the host has played on since the save this fight was loaded from (it stopped waiting for this player).
// Nothing of the host's fits this copy, and the host sends the fight as it is now as soon as this game is in.
bool g_outdated = false;
bool g_first = true;                   // no turn has started here since the fight began or was loaded

void NextKey(uint32_t* clock, uint32_t* sub) {
    const unsigned long now = DecisionClock();
    if (now != g_sub_clock) { g_sub_clock = now; g_sub = 0; }
    *clock = static_cast<uint32_t>(now);
    *sub = g_sub++;
}

bool TakeHostDice(uint32_t clock, uint32_t sub, TurnDiceMsg* out, unsigned* no) {
    for (int i = 0; i < kKeep; ++i) {
        if (g_got_live[i] && g_got[i].clock == clock && g_got[i].sub == sub) {
            *out = g_got[i];
            *no = g_got_no[i];
            g_got_live[i] = false;
            return true;
        }
    }
    return false;
}

} // namespace

void TurnDiceOnTurnStart(unsigned turn_index) {
    if (CurrentRole() == Role::None || !NetPeerConnected()) return;
    uint32_t clock = 0, sub = 0;
    NextKey(&clock, &sub);
    const bool first = g_first;
    g_first = false;
    turn_index = BattleLivingPlace(turn_index);

    if (CurrentRole() == Role::Host) {
        TurnDiceMsg m{};
        m.clock = clock;
        m.sub = sub;
        m.turn_index = turn_index;
        m.battle_state = BattleStreamState();
        m.rules_state = RulesStreamState();
        g_newest = m;
        g_have_newest = true;
        SendTurnDice(m);
        return;
    }

    if (g_outdated) return;

    // Guest: the host's dice for this turn's start, waiting for them if this machine got here
    // first -- until they come, or until the host's own report proves they never will (it is in a
    // turn and everything it sent is here), as the initiative wait does.
    TurnDiceMsg want{};
    unsigned no = 0;
    bool loaded = false;
    bool have = TakeHostDice(clock, sub, &want, &no);
    // A fight loaded in the middle of a turn: the host started this turn before this game left, so
    // nothing new comes. Its save brought that start, whatever its place in the count here.
    if (!have && first && g_have_with_save && g_with_save.clock == clock && g_with_save.turn_index == turn_index) {
        want = g_with_save;
        g_have_with_save = false;
        have = true;
        g_sub = want.sub + 1;
        loaded = g_taken_over = true;
        Logf("turn dice: this fight was loaded in the middle of the turn -- its start is rolled from the "
             "dice the host rolled it with (decision %u, turn %u)", clock, turn_index);
    }
    const DWORD start = GetTickCount();
    while (!have && PeerInBattle() && NetPeerConnected()) {
        NetPoll();
        have = TakeHostDice(clock, sub, &want, &no);
        if (have) break;
        GameStateMsg host{};
        if (PeerGameState(&host) && host.turn != kTurnBusy && NetLinkQuiet(0)) break;
        PumpMessages();
        Sleep(1);
    }
    const DWORD waited = GetTickCount() - start;
    if (!have) {
        Logf("turn dice: the host's dice for this turn's start (decision %u, turn %u) are not "
             "coming (waited %lums) -- rolling on this machine's own", clock, sub, waited);
        return;
    }
    if (want.turn_index != turn_index) {
        Logf("turn dice: the host's turn start (decision %u, #%u) is turn %u, this game's is %u -- "
             "rolling on this machine's own", clock, sub, want.turn_index, turn_index);
        return;
    }
    GuidMapCheckAtTurnStart(no);
    const int32_t b = BattleStreamState(), r = RulesStreamState();
    if (b != want.battle_state) SetBattleStreamState(want.battle_state);
    if (r != want.rules_state) SetRulesStreamState(want.rules_state);
    if (b != want.battle_state || r != want.rules_state) {
        // The second stream is each game's own until a fight's first turn: this is where it is
        // shared for the first time. Any later difference is a real one, and so is any in the
        // fight's own dice.
        if (loaded) {
            // A loaded fight begins at its seed; the host's dice are past the round's roll.
            LogV("turn dice: the loaded fight's dice now stand where the host's stood (fight dice %d -> %d, "
                 "second dice %d -> %d)", b, want.battle_state, r, want.rules_state);
        } else if (first && b == want.battle_state) {
            LogV("turn dice: first shared value of the second dice for this fight (here %d, host's %d)",
                 r, want.rules_state);
        } else {
            LogV("turn dice: this machine's dice had drifted before turn %u's start (decision %u) -- "
                 "rolling bleed, blight and Death's Door from the host's (fight dice %d -> %d, second "
                 "dice %d -> %d)", turn_index, clock, b, want.battle_state, r, want.rules_state);
        }
    }
    if (waited > 50) Logf("turn dice: waited %lums for the host's turn start", waited);
}

void OnPeerTurnDice(const TurnDiceMsg& m) {
    if (CurrentRole() != Role::Guest) return;
    if (m.with_save) {
        g_with_save = m;
        g_have_with_save = m.clock != ~0u;
        return;
    }
    ++g_came;
    // Keep the newest eight; a guest far behind consumes them in order.
    int slot = -1;
    for (int i = 0; i < kKeep && slot < 0; ++i) if (!g_got_live[i]) slot = i;
    if (slot < 0) {
        slot = 0;
        for (int i = 1; i < kKeep; ++i) {
            if (g_got[i].clock < g_got[slot].clock ||
                (g_got[i].clock == g_got[slot].clock && g_got[i].sub < g_got[slot].sub)) slot = i;
        }
    }
    g_got[slot] = m;
    g_got_live[slot] = true;
    g_got_no[slot] = g_came;
}

unsigned TurnStartsFromHost() { return g_came; }

void TurnDiceBattleOver() {
    for (int i = 0; i < kKeep; ++i) g_got_live[i] = false;
    g_sub_clock = ~0ul;
    g_sub = 0;
    g_first = true;
    g_taken_over = false;
    g_outdated = false;
    if (CurrentRole() == Role::Host) g_have_newest = false;
}

void TurnDiceCheckLoadedFight() {
    if (CurrentRole() != Role::Guest || !g_first || g_outdated || !g_have_with_save) return;
    const unsigned long now = DecisionClock();
    if (g_with_save.clock == now) return;
    g_outdated = true;
    Logf("loaded fight: this is the fight as it was after %u decision(s), the host is at %lu -- it went on "
         "without this player; the fight as it is now comes next", g_with_save.clock, now);
}

bool TurnTakenOver() { return g_taken_over; }

void TurnDiceWithSave() {
    if (CurrentRole() != Role::Host) return;
    TurnDiceMsg m{};
    m.clock = ~0u;
    if (BattleIsLive() && g_have_newest) m = g_newest;
    m.with_save = 1;
    SendTurnDice(m);
}

} // namespace ddc
