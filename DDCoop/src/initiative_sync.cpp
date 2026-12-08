// initiative_sync.cpp -- every machine rolls each round's initiative from the
// host's dice.
//
// WHY. Each decision carries the deciding machine's RNG state, so whatever was
// drawn BEFORE a decision executes never matters. The window that is NOT covered
// runs from a decision's execution to the next decision -- and the round's
// initiative roll sits inside it. One stray draw there on one machine only
// (2026-10-04: the guest drew a single extra "Battle" uniform at the start of
// bs_after_turn; app.log diff in NEXT-SESSION) and the next round is rolled from
// different dice: the host played Painel, the guest Dismas, each waited on the
// other, and the fight had to be reloaded. Chasing every possible stray draw is
// endless; closing the window is not.
//
// HOW. RollInitiative (anchor "RollInitiative %d.\n", FUN_140772fa0) is hooked.
// The host sends its Battle stream state just before rolling; each guest waits
// for that state (pumping the network, bounded) and adopts it before rolling --
// the same stream write the decision path already makes, at one more point the
// engine itself reads it. Rolls are keyed by (decision clock, rolls since that
// decision), which both machines agree on.
//
// Not covered: a SPEED that differs between machines (a buff on one side only)
// still orders a round differently. That is a state difference, not dice.

#include "initiative_sync.h"
#include "ini_gate.h"

#include <windows.h>
#include <cstring>

#include "../../third_party/minhook/include/MinHook.h"
#include "action.h"
#include "battle_probe.h"
#include "log.h"
#include "net.h"
#include "resolve.h"
#include "rng_probe.h"

namespace ddc {
namespace {

using RollFn = void (*)(uintptr_t self);
RollFn g_original = nullptr;
bool g_enabled = false;

// Rolls since the last decision: a round with no decision in it (everyone
// stunned) rolls twice at the same clock.
unsigned long g_sub_clock = ~0ul;
uint32_t g_sub = 0;

RoundRngMsg g_got[4] = {};
bool g_got_live[4] = {};

void NextKey(uint32_t* clock, uint32_t* sub) {
    const unsigned long now = DecisionClock();
    if (now != g_sub_clock) { g_sub_clock = now; g_sub = 0; }
    *clock = static_cast<uint32_t>(now);
    *sub = g_sub++;
}

bool TakeHostState(uint32_t clock, uint32_t sub, int32_t* state) {
    for (int i = 0; i < 4; ++i) {
        if (g_got_live[i] && g_got[i].clock == clock && g_got[i].sub == sub) {
            *state = g_got[i].battle_state;
            g_got_live[i] = false;
            return true;
        }
    }
    return false;
}

void Detour(uintptr_t self) {
    if (!g_enabled || CurrentRole() == Role::None || !NetPeerConnected()) {
        if (g_original) g_original(self);
        return;
    }
    uint32_t clock = 0, sub = 0;
    NextKey(&clock, &sub);

    if (CurrentRole() == Role::Host) {
        RoundRngMsg m{};
        m.clock = clock;
        m.sub = sub;
        m.battle_state = BattleStreamState();
        SendRoundRng(m);
        LogV("initiative: host rolls round (decision %u, roll %u) from dice %d", clock, sub,
             m.battle_state);
        if (g_original) g_original(self);
        return;
    }

    // Guest: the host's dice for this roll, waiting for them if this machine got
    // here first -- until they come, or until the host's own report proves they
    // never will: it is in a turn (deciding or waiting), and everything it has
    // sent is here. The host sends a round's dice BEFORE it reports the round's
    // first turn, so that report without these dice means the host's fight is not
    // at this roll at all. Not for a host that is not in this fight. (It used to
    // give up after 8 s, which a busy host could exceed.)
    // DEVELOPER TEST ONLY ([diag] test_dice_drift=1): knock this guest's dice one
    // step off before every roll -- the stray draw of 2026-10-04, on demand -- so
    // the correction below is seen working, not just assumed.
    {
        static int drift = -1;
        if (drift < 0) {
            char ini[MAX_PATH] = {};
            GetModuleFileNameA(nullptr, ini, sizeof(ini));
            char* slash = strrchr(ini, '\\');
            if (slash) slash[1] = 0;
            strcat_s(ini, "ddcoop.ini");
            drift = static_cast<int>(DdcIniInt("diag", "test_dice_drift", 0, ini));
        }
        if (drift > 0) {
            SetBattleStreamState(BattleStreamState() + 1);
            Logf("initiative: DEVELOPER TEST -- dice knocked one step off before the roll");
        }
    }
    int32_t want = 0;
    bool have = TakeHostState(clock, sub, &want);
    const DWORD start = GetTickCount();
    while (!have && PeerInBattle() && NetPeerConnected()) {
        NetPoll();
        have = TakeHostState(clock, sub, &want);
        if (have) break;
        GameStateMsg host{};
        if (PeerGameState(&host) && host.turn != kTurnBusy && NetLinkQuiet(0)) break;
        PumpMessages();
        Sleep(1);
    }
    const DWORD waited = GetTickCount() - start;
    if (have) {
        const int32_t mine = BattleStreamState();
        if (mine != want) {
            SetBattleStreamState(want);
            Logf("initiative: this machine's dice had drifted before the round's roll "
                 "(decision %u) -- rolling from the host's (%d -> %d)", clock, mine, want);
        } else {
            LogV("initiative: dice agree with the host for the round's roll (decision %u)", clock);
        }
        if (waited > 50) Logf("initiative: waited %lums for the host's roll", waited);
    } else {
        Logf("initiative: the host's dice for the round (decision %u, roll %u) are not "
             "coming (waited %lums) -- rolling on this machine's own", clock, sub, waited);
    }
    if (g_original) g_original(self);
}

} // namespace

bool InstallInitiativeSync(const Resolver& res, int enabled) {
    if (!enabled) return false;
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) {
        Logf("initiative sync: MH_Initialize failed (%d)", static_cast<int>(init));
        return false;
    }
    const uintptr_t fn = res.ResolveByStringAnchor("RollInitiative %d.\n");
    if (!fn) {
        Logf("initiative sync: OFF -- could not find RollInitiative");
        return false;
    }
    void* orig = nullptr;
    if (MH_CreateHook(reinterpret_cast<void*>(fn), reinterpret_cast<void*>(&Detour), &orig) != MH_OK ||
        MH_EnableHook(reinterpret_cast<void*>(fn)) != MH_OK) {
        Logf("initiative sync: OFF -- hook failed");
        return false;
    }
    g_original = reinterpret_cast<RollFn>(orig);
    g_enabled = true;
    Logf("initiative sync ON  RollInitiative rva=0x%llX -- every round is rolled from the "
         "host's dice", static_cast<unsigned long long>(fn - res.module_base()));
    return true;
}

void OnPeerRoundRng(const RoundRngMsg& m) {
    if (CurrentRole() != Role::Guest) return;
    // Keep the newest four; a guest far behind consumes them in order.
    int slot = -1;
    for (int i = 0; i < 4 && slot < 0; ++i) if (!g_got_live[i]) slot = i;
    if (slot < 0) {
        slot = 0;
        for (int i = 1; i < 4; ++i) {
            if (g_got[i].clock < g_got[slot].clock ||
                (g_got[i].clock == g_got[slot].clock && g_got[i].sub < g_got[slot].sub)) slot = i;
        }
    }
    g_got[slot] = m;
    g_got_live[slot] = true;
}

void InitiativeSyncBattleOver() {
    for (int i = 0; i < 4; ++i) g_got_live[i] = false;
    g_sub_clock = ~0ul;
    g_sub = 0;
}

} // namespace ddc
