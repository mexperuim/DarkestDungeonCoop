// sync_barrier.cpp -- hold both sides until each has finished loading.

#include "sync_barrier.h"

#include <windows.h>
#include <cstring>

#include "action.h"
#include "battle_probe.h"
#include "game_state.h"
#include "ini_gate.h"
#include "join.h"
#include "log.h"
#include "net.h"
#include "resync.h"
#include "seats.h"

namespace ddc {
namespace {

bool g_enabled = false;
bool g_holding = false;
DWORD g_started = 0;
char g_reason[96] = {};
unsigned long g_engages = 0;
// A RELOAD, not an arrival: the peer is still here and still in this fight when
// the hold starts, and "ready" must mean it LEFT and came BACK. Seen 2026-09-24
// 17:37: FIX DESYNC mid-fight engaged the hold, the guest -- not yet gone --
// looked ready, the hold released after 0 ms and the host played the next turn
// while the guest was unloading.
bool g_need_departure = false;
bool g_peer_departed = false;
// Which players were seen loading during this hold (bit per player). A decision
// another player sent just as the hold began is relayed at once, and a game that
// is tearing its campaign down loses it: these players are sent whatever is still
// waiting to be played when the hold ends.
uint8_t g_loading_mask = 0;
// Players the host stopped waiting for (F10), until they are here; and which of them were seen loading since.
uint8_t g_given_up = 0;
uint8_t g_given_up_away = 0;

// The peer has caught up when it is in a campaign and no longer loading.
//
// Deliberately not "the peer is in exactly my state". The two are never in
// lockstep to the frame -- the host may already be in the raid while the guest
// is finishing its loading screen -- and demanding equality would hold until the
// timeout every time, which teaches players to ignore the banner.
//
// Loading states are the ones a re-adopting guest passes through:
//   1 as_process_profile   2 as_load_campaign   25 as_loading_screen_wait
//   22/23/24 the front end it bounces off on the way
// One guest's reported state: has it arrived?
bool StateReady(const GameStateMsg& peer) {
    const int s = peer.state;

    // Still loading: as_process_profile, as_load_campaign, the loading screen,
    // or the front end it bounces off on the way through.
    if (s == 1 || s == 2 || s == 25) return false;
    if (s >= 21 && s <= 24) return false;

    const bool in_campaign = (s >= 5 && s <= 20) || s == 26 || s == 27;
    if (!in_campaign) return false;

    // ARRIVED WHERE WE ARE, not merely somewhere.
    //
    // The first version accepted any campaign state past loading, and a
    // re-adopting guest reports as_raid_start (6) on its way in -- so the barrier
    // released while the guest still had 6 -> 25 -> 7 -> 8 ahead of it. Input
    // came back, the AI took a monster turn, and the guest arrived to a fight
    // already in progress. That is the desync this barrier exists to prevent,
    // reintroduced by releasing early.
    const int mine = CurrentGameState();
    if (mine == 8 && s != 8) return false;

    // And fighting, if we are fighting. Being in the raid is not the same as
    // being in the battle: the guest needs its own battle built before any turn
    // is decided, or the opening of the fight happens without it.
    if (mine == 8 && BattleIsLive() && peer.in_battle == 0) return false;

    return true;
}

bool Away(int s) {
    return s == 1 || s == 2 || s == 3 || s == 25 || (s >= 21 && s <= 24) || s == 6 || s == 7;
}

// EVERY connected guest has caught up: in a campaign and no longer loading.
//
// Deliberately not "the peer is in exactly my state". The two are never in
// lockstep to the frame -- the host may already be in the raid while the guest
// is finishing its loading screen -- and demanding equality would hold until the
// timeout every time, which teaches players to ignore the banner.
//
// Loading states are the ones a re-adopting guest passes through:
//   1 as_process_profile   2 as_load_campaign   25 as_loading_screen_wait
//   22/23/24 the front end it bounces off on the way
//
// With several guests a reload may be for ONE of them (a newcomer, a FIX DESYNC
// press): the others never leave, so "departed" means any guest has.
bool PeerIsReady() {
    GameStateMsg st[kMaxPlayers] = {};
    bool have[kMaxPlayers] = {};
    int known = 0;
    for (uint8_t p = 1; p < kMaxPlayers; ++p) {
        have[p] = PlayerGameState(p, &st[p]);
        // A guest that has left to its own main menu is connected but not coming:
        // it is not waited for (it used to be -- until the time limit).
        // Nor is one the host has stopped waiting for.
        if (have[p] && (!st[p].following || BarrierGaveUpOn(p))) have[p] = false;
        if (have[p]) ++known;
    }
    if (known == 0) {
        // Nobody who is coming has said anything yet -- or nobody is coming at all.
        for (uint8_t p = 1; p < kMaxPlayers; ++p) {
            GameStateMsg g{};
            if (NetPlayerConnected(p) && !BarrierGaveUpOn(p) && (!PlayerGameState(p, &g) || g.following)) return false;
        }
        return true;
    }

    for (uint8_t p = 1; p < kMaxPlayers; ++p) {
        if (have[p] && Away(st[p].state)) g_loading_mask |= static_cast<uint8_t>(1u << p);
    }

    if (g_need_departure && !g_peer_departed) {
        int away_state = -1;
        for (uint8_t p = 1; p < kMaxPlayers; ++p) {
            if (have[p] && Away(st[p].state)) away_state = st[p].state;
        }
        if (away_state < 0) return false;
        g_peer_departed = true;
        Logf("sync barrier: the other side has left to reload (state %d) -- holding until "
             "it is back", away_state);
        return false;
    }

    for (uint8_t p = 1; p < kMaxPlayers; ++p) {
        if (!NetPlayerConnected(p) || BarrierGaveUpOn(p)) continue;
        GameStateMsg g{};
        if (PlayerGameState(p, &g) && !g.following) continue;      // not coming
        if (!have[p] || !StateReady(st[p])) return false;
    }
    return true;
}

} // namespace

// NO TIME LIMIT (the players' rule, 2026-10-09). The hold ends when the players it
// waits for have arrived, when they are gone, or when the player holding says so
// (F10). It used to give up after 25 s -- 90 s for a reload -- and let the game
// run on out of step, which is the thing it exists to prevent: a slow disk is
// not a reason to start a fight without someone.
void InstallSyncBarrier(int enabled) {
    g_enabled = enabled != 0;
    if (!g_enabled) return;
    Logf("sync barrier ON  -- input is held while another player is loading, released "
         "when they arrive, when they leave, or when F10 is pressed");
}

void BarrierEngageForReload(const char* why) {
    if (!g_enabled || g_holding) return;
    BarrierEngage(why);
    if (!g_holding) return;
    g_need_departure = true;
    g_peer_departed = false;
}

void BarrierStopWaiting() {
    if (!g_holding) return;
    g_holding = false;
    if (CurrentRole() == Role::Host) {
        for (uint8_t p = 1; p < kMaxPlayers; ++p) {
            GameStateMsg g{};
            if (!NetPlayerConnected(p)) continue;
            if (PlayerGameState(p, &g) && (!g.following || StateReady(g))) continue;
            g_given_up |= static_cast<uint8_t>(1u << p);
            g_given_up_away &= static_cast<uint8_t>(~(1u << p));
            Logf("sync barrier: going on without %s, whose game is still loading -- the host plays their units "
                 "until they are here", PlayerName(p));
        }
    }
    Logf("sync barrier: released after %lums -- the player chose to stop waiting (F10); "
         "whoever was loading may arrive out of step", GetTickCount() - g_started);
}

bool BarrierGaveUpOn(uint8_t seat) {
    return seat < kMaxPlayers && (g_given_up & (1u << seat)) != 0;
}

// A player the host stopped waiting for is here after all: their game holds the campaign as it was when it began to
// load, so it is sent as it is now, with everybody waiting, and their units are theirs again.
void PollGivenUp() {
    if (!g_given_up || CurrentRole() != Role::Host) return;
    for (uint8_t p = 1; p < kMaxPlayers; ++p) {
        const uint8_t bit = static_cast<uint8_t>(1u << p);
        if (!(g_given_up & bit)) continue;
        if (!NetPlayerConnected(p)) { g_given_up &= ~bit; continue; }
        GameStateMsg g{};
        if (!PlayerGameState(p, &g) || !g.following) continue;
        if (Away(g.state)) { g_given_up_away |= bit; continue; }
        if (!StateReady(g) && !((g_given_up_away & bit) && g.state >= 5 && g.state <= 20)) continue;
        g_given_up &= ~bit;
        Logf("sync barrier: %s has finished loading after all", PlayerName(p));
        ResyncNowFor(p, "a player the host had stopped waiting for is here");
    }
}

void BarrierEngage(const char* why) {
    if (!g_enabled) return;
    if (g_holding) return;
    if (!NetPeerConnected()) return;
    g_holding = true;
    g_need_departure = false;
    g_peer_departed = false;
    g_loading_mask = 0;
    g_started = GetTickCount();
    strncpy_s(g_reason, sizeof(g_reason), why ? why : "the other side is loading",
              _TRUNCATE);
    ++g_engages;
    Logf("sync barrier: HOLDING input -- %s", g_reason);
}

#ifdef DDCOOP_DEV
// [diag] test_stop_waiting=N, the host: the player presses F10 once a hold has lasted N seconds.
int TestStopWaiting() {
    static int secs = -1;
    if (secs < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        if (char* slash = strrchr(ini, '\\')) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        secs = static_cast<int>(DdcIniInt("diag", "test_stop_waiting", 0, ini));
    }
    return secs;
}
#endif

const char* BarrierWaitingFor(const char* (*name)(uint8_t seat)) {
    static char who[160] = {};
    who[0] = 0;
    if (!g_holding || CurrentRole() != Role::Host) return who;
    for (uint8_t p = 1; p < kMaxPlayers; ++p) {
        GameStateMsg g{};
        if (!NetPlayerConnected(p) || BarrierGaveUpOn(p)) continue;
        const bool have = PlayerGameState(p, &g);
        if (have && (!g.following || StateReady(g))) continue;
        if (who[0]) strcat_s(who, ", ");
        strcat_s(who, name(p));
    }
    return who;
}

void PollSyncBarrier() {
    PollGivenUp();
    if (!g_enabled || !g_holding) return;

    const DWORD held = GetTickCount() - g_started;
#ifdef DDCOOP_DEV
    if (TestStopWaiting() > 0 && CurrentRole() == Role::Host && held > TestStopWaiting() * 1000u) {
        Logf("sync barrier: DEVELOPER TEST -- still waiting for %s: the host presses F10", BarrierWaitingFor(&PlayerName));
        BarrierStopWaiting();
        return;
    }
#endif

    // Peer gone: releasing is the only sane answer. Holding a player's game
    // hostage to a machine that is no longer there is strictly worse than an
    // out-of-step guest.
    // A reloading guest may drop the connection and come back; that is the
    // reload, not the end of the game, so the hold carries on (F10 ends it).
    if (!NetPeerConnected() && g_need_departure) {
        g_peer_departed = true;
    } else if (!NetPeerConnected()) {
        g_holding = false;
        Logf("sync barrier: released after %lums -- the peer disconnected, so "
             "there is nothing left to wait for",
             held);
        return;
    }

    if (PeerIsReady()) {
        g_holding = false;
        Logf("sync barrier: released after %lums -- the other side has arrived",
             held);
        ResendPendingDecisions(g_loading_mask);
        g_loading_mask = 0;
        return;
    }
}

namespace {

// A GUEST STANDS STILL WHEN THE HOST DOES (the players' rule: when someone joins,
// everything is paused until they are in). The host says so in its state report;
// a guest that is in the dungeon itself holds for as long as the report does.
// Not while this guest is the one loading -- its "click to continue" screen must
// stay clickable -- so only once it stands in the raid.
bool HostHolding() {
    if (!g_enabled || CurrentRole() != Role::Guest || !NetPeerConnected()) return false;
    GameStateMsg host{};
    if (!PlayerGameState(0, &host) || !host.held) return false;
    // The player the host is waiting FOR is not held: it has to leave and load.
    // Its leaving is done by the frame, and a turn blocked for the hold would
    // keep the frame from ever running.
    if (RejoinPending()) return false;
    return CurrentGameState() == 8;
}

DWORD g_guest_hold_started = 0;

} // namespace

bool BarrierHolding() {
    if (g_enabled && g_holding) return true;
    const bool host_holds = HostHolding();
    if (host_holds && !g_guest_hold_started) {
        g_guest_hold_started = GetTickCount() | 1;
        Logf("sync barrier: the host is waiting for a player who is loading -- this game "
             "waits with it");
    } else if (!host_holds && g_guest_hold_started) {
        Logf("sync barrier: the host plays on after %lums -- so does this game",
             GetTickCount() - g_guest_hold_started);
        g_guest_hold_started = 0;
    }
    return host_holds;
}

const char* BarrierReason() {
    if (g_holding) return g_reason;
    return g_guest_hold_started ? "the host is waiting for a player who is loading in" : "";
}

int BarrierHeldSeconds() {
    if (g_holding) return static_cast<int>((GetTickCount() - g_started) / 1000);
    if (g_guest_hold_started) {
        return static_cast<int>((GetTickCount() - g_guest_hold_started) / 1000);
    }
    return 0;
}

void BarrierPumpBlocked() {
    PollSyncBarrier();
    if (CurrentRole() != Role::Host) return;
    static bool f10_was_down = false;
    const bool f10 = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
    if (f10 && !f10_was_down && g_holding && GetForegroundWindow() == GetActiveWindow()) {
        BarrierStopWaiting();
    }
    f10_was_down = f10;
}

} // namespace ddc
