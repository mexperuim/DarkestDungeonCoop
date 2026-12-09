// turn_dice_sync.cpp -- every machine rolls a turn's start (bleed, blight, and the death roll of a
// hero at Death's Door) from the host's dice.
//
// WHY (2026-12-09, found by the new deathsdoor test setup: the Cove party at 1 HP). A decision
// carries the deciding machine's dice and the round's initiative is rolled from the host's
// (initiative_sync.cpp), but a TURN'S START sits outside both: bs_before_turn_DOT ticks the
// actor's bleed and blight, and bs_before_turn_DOT_check_for_death rolls the death blow for a hero
// at Death's Door. Each machine rolled from its own dice, and they had drifted since the decision
// (host 1979643304, guest 2045046286): Dismas lived on the host and the Monsters player's game, and
// died on the first guest -- for good; that fight never came back together.
//
// HOW. The battle poll (battle_probe.cpp PollBattleState) runs once per logic tick BEFORE the
// engine's update, and sees every step of a turn's start (bs_before_turn_DOT in all 26 turns of
// the test, on all three games). When it first sees that step, the engine has not run it yet: the
// host sends both dice streams (Battle and Rules) there, and each guest waits for them -- pumping
// the network, bounded the way the initiative wait is -- and adopts them before its engine ticks.
// The same stream writes the decision path makes, at one more point the engine reads them.
// Keyed by (decision clock, turn starts since that decision), which every machine agrees on.

#include "turn_dice_sync.h"

#include <windows.h>
#include <cstring>

#include "action.h"
#include "battle_probe.h"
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

void NextKey(uint32_t* clock, uint32_t* sub) {
    const unsigned long now = DecisionClock();
    if (now != g_sub_clock) { g_sub_clock = now; g_sub = 0; }
    *clock = static_cast<uint32_t>(now);
    *sub = g_sub++;
}

bool TakeHostDice(uint32_t clock, uint32_t sub, TurnDiceMsg* out) {
    for (int i = 0; i < kKeep; ++i) {
        if (g_got_live[i] && g_got[i].clock == clock && g_got[i].sub == sub) {
            *out = g_got[i];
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

    if (CurrentRole() == Role::Host) {
        TurnDiceMsg m{};
        m.clock = clock;
        m.sub = sub;
        m.turn_index = turn_index;
        m.battle_state = BattleStreamState();
        m.rules_state = RulesStreamState();
        SendTurnDice(m);
        return;
    }

    // Guest: the host's dice for this turn's start, waiting for them if this machine got here
    // first -- until they come, or until the host's own report proves they never will (it is in a
    // turn and everything it sent is here), as the initiative wait does.
    TurnDiceMsg want{};
    bool have = TakeHostDice(clock, sub, &want);
    const DWORD start = GetTickCount();
    while (!have && PeerInBattle() && NetPeerConnected()) {
        NetPoll();
        have = TakeHostDice(clock, sub, &want);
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
    const int32_t b = BattleStreamState(), r = RulesStreamState();
    if (b != want.battle_state) SetBattleStreamState(want.battle_state);
    if (r != want.rules_state) SetRulesStreamState(want.rules_state);
    if (b != want.battle_state || r != want.rules_state) {
        LogV("turn dice: this machine's dice had drifted before turn %u's start (decision %u) -- "
             "rolling bleed, blight and Death's Door from the host's", turn_index, clock);
    }
    if (waited > 50) Logf("turn dice: waited %lums for the host's turn start", waited);
}

void OnPeerTurnDice(const TurnDiceMsg& m) {
    if (CurrentRole() != Role::Guest) return;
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
}

void TurnDiceBattleOver() {
    for (int i = 0; i < kKeep; ++i) g_got_live[i] = false;
    g_sub_clock = ~0ul;
    g_sub = 0;
}

} // namespace ddc
