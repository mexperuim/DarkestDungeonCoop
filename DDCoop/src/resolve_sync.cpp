// resolve_sync.cpp -- every machine rolls a hero's resolve check (affliction or
// virtue at 100 stress) from the host's dice.
//
// WHY (2026-11-12, a player's report). A decision carries the deciding
// machine's dice for both streams (Battle and Rules), so a resolve check INSIDE
// an action has always rolled the same everywhere (NEXT-SESSION 2026-09-12). A
// check with no decision in front of it did not: stress from a bleed or blight
// ticking at the start of a turn, an afflicted hero's outburst. Each machine
// rolled its own -- Selfish on one, Focused on the other -- and the snapshot then
// wrote the host's five ids over the guest's (desync.cpp). That write never
// brought the buffs an affliction or virtue carries, so the hero fought on with
// other stats on that machine for the rest of the fight: misses on one screen,
// hits on the other, the "same dice, different result" desyncs of that report.
//
// HOW, as initiative_sync.cpp does for the round's roll. The check is the one
// function that writes both pending ids; this build's assert strings
// "Actor::SetPendingAffliction" and "Actor::SetPendingVirtue" are both inside it
// (rva 0x4A43B0 on 2026-11-12; found by those strings at start-up, not by
// address). It reads no stack arguments (hero in rdx; r8/r9 written before they
// are read) and its one caller ignores the result, so the detour forwards the
// four register arguments. In a fight the host sends both dice states and the
// hero just before the check; each guest waits for them (pumping the network,
// bounded the same way the initiative wait is) and adopts them before its own
// check -- the stream writes the decision path already makes, at one more point
// the engine reads them. Keyed by (decision clock, checks since that decision).
// Outside fights the guest never runs a check of its own that matters: the
// party sync adopts the host's mental state there (trinket_sync.cpp).

#include "resolve_sync.h"

#include <windows.h>
#include <cstring>

#include "dd_offsets.h"
#include "../../third_party/minhook/include/MinHook.h"
#include "action.h"
#include "battle_probe.h"
#include "controller.h"
#include "guid_map.h"
#include "ini_gate.h"
#include "log.h"
#include "net.h"
#include "resolve.h"
#include "rng_probe.h"

namespace ddc {
using namespace off;   // dd_offsets.h
namespace {

using CheckFn = uintptr_t (*)(uintptr_t a, uintptr_t hero, uintptr_t c, uintptr_t d);
CheckFn g_original = nullptr;
bool g_enabled = false;

unsigned long g_sub_clock = ~0ul;
uint32_t g_sub = 0;

constexpr int kKeep = 8;
ResolveRngMsg g_got[kKeep] = {};
bool g_got_live[kKeep] = {};

void NextKey(uint32_t* clock, uint32_t* sub) {
    const unsigned long now = DecisionClock();
    if (now != g_sub_clock) { g_sub_clock = now; g_sub = 0; }
    *clock = static_cast<uint32_t>(now);
    *sub = g_sub++;
}

bool TakeHostState(uint32_t clock, uint32_t sub, ResolveRngMsg* out) {
    for (int i = 0; i < kKeep; ++i) {
        if (g_got_live[i] && g_got[i].clock == clock && g_got[i].sub == sub) {
            *out = g_got[i];
            g_got_live[i] = false;
            return true;
        }
    }
    return false;
}

uintptr_t Detour(uintptr_t a, uintptr_t hero, uintptr_t c, uintptr_t d) {
    if (!g_enabled || CurrentRole() == Role::None || !NetPeerConnected() || !hero) {
        return g_original ? g_original(a, hero, c, d) : 0;
    }
    if (!BattleIsLive()) {
        // OUTSIDE A FIGHT ONLY THE HOST ROLLS (2026-12-30). A trap's stress is replayed on the
        // guests (effect_sync.cpp), it took their Reynauld to 100, and their own games then
        // rolled: paranoid there, nothing on the host. The host's result comes with the party
        // state, and its save brings the hero's changes (trinket_sync.cpp ApplyParty). The
        // function returns nothing; skipping it only leaves the hero at 100 until then.
        float stress = 0.0f;
        __try { stress = *reinterpret_cast<const float*>(hero + kHero_Stress); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        const bool guest = CurrentRole() == Role::Guest;
        char who[48] = {};
        ActorName(hero, who, sizeof(who));
        if (guest) {
            if (stress >= 100.0f) LogV("resolve check: %s is at %.0f stress outside a fight -- the host rolls it", who, stress);
            return 0;
        }
        const uintptr_t r = g_original ? g_original(a, hero, c, d) : 0;
        if (stress >= 100.0f) {
            int now[4] = {};
            __try { memcpy(now, reinterpret_cast<const void*>(hero + kHero_Affliction), 8); memcpy(now + 2, reinterpret_cast<const void*>(hero + kHero_PendingAffliction), 8); }
            __except (EXCEPTION_EXECUTE_HANDLER) {}
            LogV("resolve check: %s at %.0f stress outside a fight -- affliction %d, virtue %d, about to show %d / %d",
                 who, stress, now[0], now[1], now[2], now[3]);
        }
        return r;
    }
    uint32_t clock = 0, sub = 0;
    NextKey(&clock, &sub);
    const uint32_t local = ActorGuid(hero);
    char name[48] = {};
    ActorName(hero, name, sizeof(name));

    if (CurrentRole() == Role::Host) {
        ResolveRngMsg m{};
        m.clock = clock;
        m.sub = sub;
        m.hero = local;   // the host's numbering is the wire's
        m.battle_state = BattleStreamState();
        m.rules_state = RulesStreamState();
        SendResolveRng(m);
        Logf("resolve check: %s (guid %u) is tested at 100 stress -- every game rolls it "
             "from these dice (decision %u, check %u)", name[0] ? name : "?", local, clock, sub);
        return g_original ? g_original(a, hero, c, d) : 0;
    }

    // Guest: wait until the host's dice for this check arrive, or until the host's
    // own report proves they never will (it is in a turn and everything it sent
    // is here) -- exactly the initiative wait.
    // DEVELOPER TEST ONLY ([diag] test_dice_drift=1, shared with initiative_sync):
    // knock this guest's dice one step off before every check, so the correction
    // below is seen working, not just assumed.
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
            SetRulesStreamState(RulesStreamState() + 1);
            SetBattleStreamState(BattleStreamState() + 1);
            Logf("resolve check: DEVELOPER TEST -- dice knocked one step off before the check");
        }
    }
    ResolveRngMsg want{};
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
    if (have && FromWireGuid(want.hero) == local) {
        const int b = BattleStreamState(), r = RulesStreamState();
        SetBattleStreamState(want.battle_state);
        SetRulesStreamState(want.rules_state);
        if (b != want.battle_state || r != want.rules_state) {
            Logf("resolve check: %s (guid %u) -- this game's dice had drifted; rolling from "
                 "the host's, so the affliction or virtue is the same on every screen",
                 name[0] ? name : "?", local);
        } else {
            Logf("resolve check: %s (guid %u) rolled from the same dice as the host's",
                 name[0] ? name : "?", local);
        }
    } else if (have) {
        Logf("resolve check: the host tested another hero here (its guid %u, this one %u) -- "
             "the fights had already parted; rolling on this game's dice and leaving it to "
             "the fight check", want.hero, local);
    } else {
        Logf("resolve check: the host never tested %s (guid %u) at this point (waited %lums) "
             "-- the fights had already parted; rolling on this game's dice",
             name[0] ? name : "?", local, waited);
    }
    if (have && waited > 50) Logf("resolve check: waited %lums for the host's dice", waited);
    return g_original ? g_original(a, hero, c, d) : 0;
}

} // namespace

bool InstallResolveSync(const Resolver& res, int enabled) {
    if (!enabled) return false;
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) {
        Logf("resolve sync: MH_Initialize failed (%d)", static_cast<int>(init));
        return false;
    }
    // Both asserts must name the same function, or this is not the check.
    const uintptr_t fn = res.ResolveByStringAnchor("Actor::SetPendingAffliction");
    const uintptr_t fn2 = res.ResolveByStringAnchor("Actor::SetPendingVirtue");
    if (!fn || fn != fn2) {
        Logf("resolve sync: OFF -- the resolve check was not found (affliction anchor %p, "
             "virtue anchor %p)", reinterpret_cast<void*>(fn), reinterpret_cast<void*>(fn2));
        return false;
    }
    void* orig = nullptr;
    if (MH_CreateHook(reinterpret_cast<void*>(fn), reinterpret_cast<void*>(&Detour), &orig) != MH_OK ||
        MH_EnableHook(reinterpret_cast<void*>(fn)) != MH_OK) {
        Logf("resolve sync: OFF -- hook failed");
        return false;
    }
    g_original = reinterpret_cast<CheckFn>(orig);
    g_enabled = true;
    Logf("resolve sync ON  resolve check rva=0x%llX -- in a fight, every hero's affliction "
         "or virtue is rolled from the host's dice",
         static_cast<unsigned long long>(fn - res.module_base()));
    return true;
}

void OnPeerResolveRng(const ResolveRngMsg& m) {
    if (CurrentRole() != Role::Guest) return;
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

void ResolveSyncBattleOver() {
    for (int i = 0; i < kKeep; ++i) g_got_live[i] = false;
    g_sub_clock = ~0ul;
    g_sub = 0;
}

} // namespace ddc
