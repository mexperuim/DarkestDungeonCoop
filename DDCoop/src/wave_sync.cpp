// wave_sync.cpp -- the Farmstead's waves, rolled from the host's dice everywhere.
//
// THE FARMSTEAD (Color of Madness) is a wave quest: after the stone's
// "start_endless" the party is TELEPORTED from area to area, and the engine's
// WaveLogic (Raid+0x5F38) decides each area and each wave's monsters from the
// Rules dice stream (0x2ADD250). Two machines roll those at different moments
// with different dice, and Onward is a host-only click. Seen in the 2026-10-23
// hand test: the guest teleported by itself, the room-follow code moved it as
// well, and its engine started ITS OWN wave fight with other monsters -- a stall,
// then two reloads. After Onward it never moved at all.
//
// THE ROLLS (this build, from the decompile; all one argument, WaveLogic*):
//   Pick     0x50C2A0  the next area for wave N (cached per wave at +0x08)
//   Bag      0x511750  a wave's monster bag
//   Count    0x50D460  waves until the next curio (-> +0x2FC)
//   Move     0x50D310  MoveToNewArea (it draws too, 0x50C6F0)
//   Action   0x50DA40  PerformNextAction: spawns the wave (RaidDisplay's area
//                      arrival 0x764E80 calls it, in every dungeon)
//   Battle   0x50CCA0  the in-fight wave step (reinforcements, wave end)
//   Teleport 0x76FDA0  RaidDisplay::StartTeleportWait: the teleport's target
// Onward is 0x6F2640, the button's handler: it sets +0x374 = 1 and +0x378 =
// 0.33 s, which WaveLogic::Update (0x50CA10) counts down with the frame's dt.
//
// HOW. The host reports every one of those calls that drew dice: which, the wave
// count (+0x26C) and argument it ran with -- together they name the roll on every
// machine -- the Rules state before and after, and what it decided. A guest about
// to make the same call sets the Rules state to the host's "before" (the single
// write rng_probe's resolve check already makes), lets the engine roll, and
// compares. A guest that got there first rolls its own and is checked when the
// host's report arrives. Only a call whose outcome differs ends in the host's save
// (ResyncReason::Wave) -- the same road as before, now the exception.
//
// ONWARD. The host's move is complete once its PerformNextAction has run; only
// then is Onward sent, so a guest has every roll of the move in hand before it
// makes it. The guest presses its own Onward through the engine's handler when
// it stands where the host stood (same wave, waiting for Onward, no fight).

#include "wave_sync.h"
#include "ini_gate.h"

#include <windows.h>
#include <deque>

#include "../../third_party/minhook/include/MinHook.h"
#include "battle_probe.h"
#include "dd_offsets.h"
#include "game_state.h"
#include "log.h"
#include "net.h"
#include "resolve.h"
#include "rng_probe.h"
#include "seats.h"
#include "sync_barrier.h"

namespace ddc {
namespace {

constexpr ptrdiff_t kWaveUpdate    = 0x50CA10;  // WaveLogic::Update(this, float dt)
constexpr ptrdiff_t kPick          = 0x50C2A0;
constexpr ptrdiff_t kBag           = 0x511750;
constexpr ptrdiff_t kCount         = 0x50D460;
constexpr ptrdiff_t kMove          = 0x50D310;
constexpr ptrdiff_t kAction        = 0x50DA40;
constexpr ptrdiff_t kBattleStep    = 0x50CCA0;
constexpr ptrdiff_t kStartTeleport = 0x76FDA0;
constexpr ptrdiff_t kOnward        = 0x6F2640;

// The quest type StartTeleportWait compares with to know it is in a wave quest:
// *(int*)(*(Quest+0x108)+0x40) == this global.
constexpr ptrdiff_t kGlobal_WaveQuestType = 0x2628598;
constexpr ptrdiff_t kRaid_Quest = 0x52C0;
constexpr ptrdiff_t kQuest_Def = 0x108;
constexpr ptrdiff_t kQuestDef_Type = 0x40;
constexpr ptrdiff_t kRaid_Wave = 0x5F38;

constexpr ptrdiff_t kWave_AreaIndex    = 0x38;   // which of +0x20's areas
constexpr ptrdiff_t kWave_State        = 0x264;  // 2 = between waves, Onward offered
constexpr ptrdiff_t kWave_NextAction   = 0x268;
constexpr ptrdiff_t kWave_Completed    = 0x26C;
constexpr ptrdiff_t kWave_UntilCurio   = 0x2FC;
constexpr ptrdiff_t kWave_Transition   = 0x374;  // u8, set by Onward
constexpr ptrdiff_t kWave_TransitionT  = 0x378;  // float, counted down by Update
constexpr ptrdiff_t kWave_MashBegin    = 0x380;  // the monsters queued for the wave
constexpr ptrdiff_t kWave_MashEnd      = 0x388;
constexpr ptrdiff_t kWave_TeleportWait = 0x3D0;  // u8
constexpr ptrdiff_t kGlobal_RaidDisplay = 0x118E570;
constexpr ptrdiff_t kDisplay_State = 0x40B0;
constexpr int32_t kDisplayExploring = 2;   // tile_fight.cpp: the screen at rest in an area
constexpr ptrdiff_t kDisplay_TeleportDest = 0x46A8;

using OneFn = void (*)(uintptr_t);
using IntFn = int (*)(uintptr_t);
using PickFn = uintptr_t (*)(uintptr_t, uint32_t);
using UpdateFn = void (*)(uintptr_t, float);
using OnwardFn = void (*)(uintptr_t, uintptr_t);

uintptr_t g_base = 0;
PickFn g_pick = nullptr;
OneFn g_bag = nullptr;
IntFn g_count = nullptr;
OneFn g_move = nullptr;
OneFn g_action = nullptr;
OneFn g_battle = nullptr;
OneFn g_teleport = nullptr;
UpdateFn g_update = nullptr;
OnwardFn g_onward = nullptr;

int g_depth = 0;              // a roll inside a roll is part of the outer one
std::deque<WaveStepMsg> g_host_rolls;   // guest: the host's rolls not made here yet
std::deque<WaveStepMsg> g_own_rolls;    // guest: rolls made here before the host's came
bool g_have_onward = false;   // guest: the host's Onward, not pressed here yet
WaveStepMsg g_host_onward{};
bool g_chain = false;         // guest: pressed; the move is not complete here yet
bool g_chain_fired = false;
bool g_pressing = false;
bool g_host_moving = false;   // host: Onward fired; sent once PerformNextAction ran
WaveStepMsg g_host_move{};
int g_resynced_at = -1;       // the wave a resync was asked for (once each)
int g_test_onward = 0;        // [diag] test_wave_onward
int g_test_pressed_at = -1;

const char* KindName(uint8_t k) {
    switch (static_cast<WaveKind>(k)) {
    case WaveKind::Onward: return "Onward";
    case WaveKind::Pick: return "the next area";
    case WaveKind::Bag: return "the wave's monsters";
    case WaveKind::Count: return "waves until the next curio";
    case WaveKind::Move: return "the move to the next area";
    case WaveKind::Action: return "the wave's spawn";
    case WaveKind::Battle: return "the fight's wave step";
    case WaveKind::Teleport: return "the teleport's target";
    }
    return "?";
}

template <typename T>
T Get(uintptr_t at, T fallback = T{}) {
    if (!at) return fallback;
    __try {
        return *reinterpret_cast<volatile T*>(at);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return fallback;
    }
}

uintptr_t Raid() { return Get<uintptr_t>(g_base + off::kGlobal_Raid); }

uintptr_t Wave() {
    const uintptr_t r = Raid();
    return r ? Get<uintptr_t>(r + kRaid_Wave) : 0;
}

bool InWaveQuest() {
    const uintptr_t r = Raid();
    if (!r) return false;
    const uintptr_t q = Get<uintptr_t>(r + kRaid_Quest);
    const uintptr_t def = q ? Get<uintptr_t>(q + kQuest_Def) : 0;
    if (!def) return false;
    return Get<int>(def + kQuestDef_Type, -1) == Get<int>(g_base + kGlobal_WaveQuestType, -2);
}

bool Linked() { return CurrentRole() != Role::None && NetPeerConnected(); }
bool IsGuest() { return CurrentRole() == Role::Guest && NetPeerConnected(); }
bool IsHost() { return CurrentRole() == Role::Host && NetPeerConnected(); }

int MashCount(uintptr_t wave) {
    const uintptr_t b = Get<uintptr_t>(wave + kWave_MashBegin);
    const uintptr_t e = Get<uintptr_t>(wave + kWave_MashEnd);
    return (b && e >= b) ? static_cast<int>((e - b) / 8) : -1;
}

void ForgetAll() {
    g_host_rolls.clear();
    g_own_rolls.clear();
    g_have_onward = false;
    g_chain = false;
    g_chain_fired = false;
    g_host_moving = false;
}

void Diverged(const WaveStepMsg& host, int32_t post, int32_t result, const char* how) {
    Logf("wave: %s came out differently here (%s) -- this game takes the host's save",
         KindName(host.kind), how);
    LogV("wave:   wave %d arg %d  host dice %d -> %d result %d  here -> %d result %d",
         host.waves, host.arg, host.pre, host.post, host.result, post, result);
    g_have_onward = false;
    g_chain = false;
    if (g_resynced_at == host.waves) return;   // once per wave: a second is said, not looped on
    g_resynced_at = host.waves;
    SendResyncRequest(ResyncReason::Wave);
}

// Same roll on both machines? aligned: this game rolled from the host's dice.
void Compare(const WaveStepMsg& host, int32_t post, int32_t result, bool aligned) {
    if (host.result != result) {
        Diverged(host, post, result, "a different outcome");
    } else if (aligned && host.post != post) {
        Diverged(host, post, result, "the same dice drew differently");
    } else {
        LogV("wave: %s for wave %d matches the host's (%d)%s", KindName(host.kind),
             host.waves, result, aligned ? "" : " -- rolled here first");
    }
}

bool SameRoll(const WaveStepMsg& a, uint8_t kind, int32_t waves, int32_t arg) {
    return a.kind == kind && a.waves == waves && a.arg == arg;
}

// Around one engine call that may roll. Host: report it. Guest: roll it from the
// host's dice when they are here, and check it either way.
struct Roll {
    uint8_t kind = 0;
    int32_t waves = 0;
    int32_t arg = 0;
    int32_t pre = 0;
    int32_t saved = 0;
    bool top = false;
    bool aligned = false;
    WaveStepMsg host{};
};

Roll Begin(WaveKind kind, uintptr_t wave, int32_t arg) {
    Roll r;
    r.kind = static_cast<uint8_t>(kind);
    r.top = (g_depth == 0) && Linked() && InWaveQuest();
    ++g_depth;
    if (!r.top) return r;
    r.waves = Get<int32_t>(wave + kWave_Completed);
    r.arg = arg;
    r.pre = RulesStreamState();
    if (!r.pre || !IsGuest()) return r;
    for (auto it = g_host_rolls.begin(); it != g_host_rolls.end(); ++it) {
        if (!SameRoll(*it, r.kind, r.waves, r.arg)) continue;
        r.host = *it;
        if (r.host.pre != r.pre && !SetRulesStreamState(r.host.pre)) break;
        r.saved = r.pre;
        r.pre = r.host.pre;
        r.aligned = true;
        break;
    }
    return r;
}

void End(const Roll& r, int32_t result) {
    --g_depth;
    if (!r.top) return;
    const int32_t post = RulesStreamState();
    const bool rolled = post != r.pre;
    if (CurrentRole() == Role::Host) {
        if (!rolled) return;
        WaveStepMsg m{};
        m.kind = r.kind;
        m.waves = r.waves;
        m.arg = r.arg;
        m.pre = r.pre;
        m.post = post;
        m.result = result;
        SendWaveStep(m);
        LogV("wave: host rolled %s for wave %d (arg %d): dice %d -> %d, result %d",
             KindName(r.kind), r.waves, r.arg, r.pre, post, result);
        return;
    }
    if (r.aligned) {
        if (!rolled) {
            // A cached answer here: nothing was drawn, so the dice go back to what
            // the engine had, and the host's roll waits for the call that draws.
            if (r.saved != r.pre) SetRulesStreamState(r.saved);
            return;
        }
        for (auto it = g_host_rolls.begin(); it != g_host_rolls.end(); ++it) {
            if (SameRoll(*it, r.kind, r.waves, r.arg)) { g_host_rolls.erase(it); break; }
        }
        Compare(r.host, post, result, true);
        return;
    }
    if (!rolled) return;
    WaveStepMsg own{};
    own.kind = r.kind;
    own.waves = r.waves;
    own.arg = r.arg;
    own.pre = r.pre;
    own.post = post;
    own.result = result;
    g_own_rolls.push_back(own);
    while (g_own_rolls.size() > 64) g_own_rolls.pop_front();
    LogV("wave: rolled %s for wave %d before the host's roll arrived", KindName(r.kind),
         r.waves);
}

uintptr_t PickDetour(uintptr_t wave, uint32_t idx) {
    Roll r = Begin(WaveKind::Pick, wave, static_cast<int32_t>(idx));
    const uintptr_t chosen = g_pick(wave, idx);
    // Which of the wave's areas: an index means the same on both machines, a
    // pointer does not.
    int32_t which = -1;
    const uintptr_t b = Get<uintptr_t>(wave + 0x20), e = Get<uintptr_t>(wave + 0x28);
    for (uintptr_t p = b; chosen && b && p < e && which < 64; p += 0x10) {
        const uintptr_t entry = Get<uintptr_t>(p);
        if (entry && Get<uintptr_t>(entry + 8) == chosen) { which = static_cast<int32_t>((p - b) / 0x10); break; }
    }
    End(r, which);
    return chosen;
}

void BagDetour(uintptr_t wave) {
    Roll r = Begin(WaveKind::Bag, wave, 0);
    g_bag(wave);
    End(r, 0);
}

int CountDetour(uintptr_t wave) {
    Roll r = Begin(WaveKind::Count, wave, 0);
    const int n = g_count(wave);
    End(r, n);
    return n;
}

void MoveDetour(uintptr_t wave) {
    Roll r = Begin(WaveKind::Move, wave, 0);
    g_move(wave);
    End(r, 0);
}

void BattleStepDetour(uintptr_t wave) {
    Roll r = Begin(WaveKind::Battle, wave, 0);
    g_battle(wave);
    End(r, Get<int32_t>(wave + kWave_Completed) * 100 + Get<int32_t>(wave + kWave_UntilCurio));
}

void ActionDetour(uintptr_t wave) {
    Roll r = Begin(WaveKind::Action, wave, Get<int32_t>(wave + kWave_NextAction));
    g_action(wave);
    End(r, MashCount(wave));
    if (!r.top) return;
    if (g_host_moving && CurrentRole() == Role::Host) {
        // The move is complete: every roll of it has been sent. Now the guests
        // may make it.
        g_host_moving = false;
        g_host_move.result = Get<int32_t>(wave + kWave_AreaIndex);
        SendWaveStep(g_host_move);
        Logf("wave: Onward -- the party moved to the next area; the other players follow");
    } else if (g_chain && CurrentRole() == Role::Guest) {
        g_chain = false;
        Logf("wave: arrived in the next area with the host's wave");
    }
}

void TeleportDetour(uintptr_t display) {
    Roll r = Begin(WaveKind::Teleport, Wave(), 0);
    g_teleport(display);
    End(r, Get<int32_t>(display + kDisplay_TeleportDest));
}

void UpdateDetour(uintptr_t wave, float dt) {
    const bool armed = Get<uint8_t>(wave + kWave_Transition) != 0;
    const float before = Get<float>(wave + kWave_TransitionT);
    const int32_t waves = Get<int32_t>(wave + kWave_Completed);
    g_update(wave, dt);
    if (!armed || !Linked()) return;
    const float after = Get<float>(wave + kWave_TransitionT);
    const bool fired = Get<uint8_t>(wave + kWave_Transition) == 0 && after < 0.0f && after != before;
    if (!fired) return;
    if (CurrentRole() == Role::Host && InWaveQuest()) {
        g_host_moving = true;
        g_host_move = WaveStepMsg{};
        g_host_move.kind = static_cast<uint8_t>(WaveKind::Onward);
        g_host_move.waves = waves;
        g_host_move.arg = Get<int32_t>(wave + kWave_NextAction);
    } else if (g_chain && CurrentRole() == Role::Guest) {
        g_chain_fired = true;
        const int32_t here = Get<int32_t>(wave + kWave_AreaIndex);
        if (here != g_host_onward.result) {
            WaveStepMsg h = g_host_onward;
            h.kind = static_cast<uint8_t>(WaveKind::Pick);
            Diverged(h, 0, here, "a different area");
        }
    }
}

void OnwardDetour(uintptr_t a, uintptr_t b) {
    // MOVING ON IS THE HOST'S CALL (the players' rule: the host drives movement).
    // A guest's own Onward would teleport it alone; it presses only the host's.
    if (IsGuest() && !g_pressing) {
        Logf("wave: Onward on a guest is the host's to press -- ignored");
        return;
    }
    g_onward(a, b);
}

bool HookOne(ptrdiff_t rva, void* detour, void** original, const char* what) {
    void* at = reinterpret_cast<void*>(g_base + rva);
    if (MH_CreateHook(at, detour, original) != MH_OK || MH_EnableHook(at) != MH_OK) {
        Logf("wave sync: could not hook %s at rva 0x%llX", what,
             static_cast<unsigned long long>(rva));
        return false;
    }
    return true;
}

// The guest stands where the host stood when it pressed: the same wave, Onward
// on offer, no transition or teleport running, no fight.
bool ReadyToFollow(uintptr_t wave) {
    return Get<int32_t>(wave + kWave_Completed) == g_host_onward.waves &&
           Get<int32_t>(wave + kWave_State) == 2 &&
           Get<uint8_t>(wave + kWave_Transition) == 0 &&
           Get<uint8_t>(wave + kWave_TeleportWait) == 0;
}

// A move the engine is making and finishes by itself: Onward's countdown, the
// teleport's wait, or the arrival in the new area (RaidDisplay state 7, whose
// handler 0x764E80 places the party and calls PerformNextAction).
bool MoveUnderway(uintptr_t wave) {
    const uintptr_t display = Get<uintptr_t>(g_base + kGlobal_RaidDisplay);
    return Get<uint8_t>(wave + kWave_Transition) != 0 ||
           Get<uint8_t>(wave + kWave_TeleportWait) != 0 ||
           (display && Get<int32_t>(display + kDisplay_State) == 7);
}

bool FightHereOrComing() {
    if (BattleIsLive()) return true;
    const int bs = OwnBattleState();
    return bs >= 1 && bs <= 4;
}

// [diag] test_wave_onward: every guest stands in this raid, following, no one loading.
bool EveryoneHere() {
    if (BarrierHolding()) return false;
    for (uint8_t p = 1; p < kMaxPlayers; ++p) {
        if (!NetPlayerConnected(p)) continue;
        GameStateMsg r{};
        if (!PlayerGameState(p, &r) || r.state != 8 || !r.following || r.in_battle) return false;
    }
    return true;
}

void PressOnward(const char* who) {
    g_pressing = true;
    __try {
        OnwardDetour(0, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("wave: FAULTED pressing Onward (%s)", who);
    }
    g_pressing = false;
}

} // namespace

void OnPeerWaveStep(const WaveStepMsg& m) {
    if (!IsGuest()) return;
    if (m.kind == static_cast<uint8_t>(WaveKind::Onward)) {
        g_host_onward = m;
        g_have_onward = true;
        Logf("wave: the host pressed Onward -- this game follows when it stands where the "
             "host stood (wave %d)", m.waves);
        return;
    }
    for (auto it = g_own_rolls.begin(); it != g_own_rolls.end(); ++it) {
        if (!SameRoll(*it, m.kind, m.waves, m.arg)) continue;
        const WaveStepMsg own = *it;
        g_own_rolls.erase(it);
        Compare(m, own.post, own.result, false);
        return;
    }
    g_host_rolls.push_back(m);
    while (g_host_rolls.size() > 64) g_host_rolls.pop_front();
}

bool WaveFollowPending() {
    if (!IsGuest() || !InWaveQuest()) return false;
    if (g_chain) return true;
    const uintptr_t wave = Wave();
    if (!wave) return false;
    if (MoveUnderway(wave)) return true;
    return g_have_onward && (ReadyToFollow(wave) || FightHereOrComing());
}

bool WaveFightMustWait() {
    if (!IsGuest() || !InWaveQuest()) return false;
    if (WaveFollowPending()) return true;
    const uintptr_t display = Get<uintptr_t>(g_base + kGlobal_RaidDisplay);
    return display && Get<int32_t>(display + kDisplay_State) != kDisplayExploring;
}

bool WaveMoveIsOurs() {
    if (WaveFollowPending()) return true;
    if (!IsGuest()) return false;
    for (const auto& h : g_host_rolls) {
        if (h.kind == static_cast<uint8_t>(WaveKind::Teleport)) return true;   // its teleport is coming
    }
    return false;
}

void PollWaveSync() {
    if (!g_update) return;
    const int st = CurrentGameState();
    if (st != 6 && st != 7 && st != 8) {
        if (!g_host_rolls.empty() || !g_own_rolls.empty() || g_have_onward || g_chain) ForgetAll();
        return;
    }
    if (st != 8) return;
    const uintptr_t wave = Wave();
    if (!wave || !InWaveQuest()) return;

    if (CurrentRole() == Role::Host && g_test_onward && !BattleIsLive() && EveryoneHere() &&
        Get<int32_t>(wave + kWave_State) == 2 && Get<uint8_t>(wave + kWave_Transition) == 0 &&
        Get<uint8_t>(wave + kWave_TeleportWait) == 0 &&
        Get<int32_t>(wave + kWave_Completed) != g_test_pressed_at) {
        g_test_pressed_at = Get<int32_t>(wave + kWave_Completed);
        Logf("wave: TEST -- pressing Onward on the host (wave %d)", g_test_pressed_at);
        PressOnward("test");
    }

    if (!IsGuest()) return;
    // A roll from a wave this game has left behind will not be made here again.
    const int32_t now_waves = Get<int32_t>(wave + kWave_Completed);
    while (!g_host_rolls.empty() && g_host_rolls.front().waves + 1 < now_waves) g_host_rolls.pop_front();
    if (g_chain && !g_chain_fired && Get<uint8_t>(wave + kWave_Transition) == 0 &&
        Get<int32_t>(wave + kWave_State) == 2) {
        // Pressed, and the engine dropped it without moving: nothing will move
        // this game now but the host's save.
        WaveStepMsg h = g_host_onward;
        Diverged(h, 0, -1, "Onward did not take");
        return;
    }
    if (!g_have_onward || g_chain || FightHereOrComing()) return;
    const int32_t here = Get<int32_t>(wave + kWave_Completed);
    if (here > g_host_onward.waves) {
        Diverged(g_host_onward, 0, here, "this game is further on");
        return;
    }
    if (!ReadyToFollow(wave)) return;
    g_have_onward = false;
    g_chain = true;
    g_chain_fired = false;
    Logf("wave: Onward -- following the host to the next area");
    PressOnward("following the host");
}

bool InstallWaveSync(const Resolver& res, int enabled) {
    if (!enabled) return false;
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) return false;
    g_base = res.module_base();

    char ini[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, ini, sizeof(ini));
    if (char* slash = strrchr(ini, '\\')) slash[1] = 0;
    strcat_s(ini, "ddcoop.ini");
    g_test_onward = static_cast<int>(DdcIniInt("diag", "test_wave_onward", 0, ini));

    bool ok = true;
    void* o = nullptr;
    ok &= HookOne(kPick, reinterpret_cast<void*>(&PickDetour), &o, "WaveLogic next area");
    g_pick = reinterpret_cast<PickFn>(o);
    ok &= HookOne(kBag, reinterpret_cast<void*>(&BagDetour), &o, "WaveLogic monster bag");
    g_bag = reinterpret_cast<OneFn>(o);
    ok &= HookOne(kCount, reinterpret_cast<void*>(&CountDetour), &o, "WaveLogic curio count");
    g_count = reinterpret_cast<IntFn>(o);
    ok &= HookOne(kMove, reinterpret_cast<void*>(&MoveDetour), &o, "WaveLogic::MoveToNewArea");
    g_move = reinterpret_cast<OneFn>(o);
    ok &= HookOne(kAction, reinterpret_cast<void*>(&ActionDetour), &o,
                  "WaveLogic::PerformNextAction");
    g_action = reinterpret_cast<OneFn>(o);
    ok &= HookOne(kBattleStep, reinterpret_cast<void*>(&BattleStepDetour), &o,
                  "WaveLogic fight step");
    g_battle = reinterpret_cast<OneFn>(o);
    ok &= HookOne(kStartTeleport, reinterpret_cast<void*>(&TeleportDetour), &o,
                  "RaidDisplay::StartTeleportWait");
    g_teleport = reinterpret_cast<OneFn>(o);
    ok &= HookOne(kOnward, reinterpret_cast<void*>(&OnwardDetour), &o, "the Onward button");
    g_onward = reinterpret_cast<OnwardFn>(o);
    // Last: it is what starts a guest's move, so everything above must be in place.
    if (ok) ok &= HookOne(kWaveUpdate, reinterpret_cast<void*>(&UpdateDetour), &o,
                          "WaveLogic::Update");
    g_update = ok ? reinterpret_cast<UpdateFn>(o) : nullptr;
    if (!ok) {
        Logf("wave sync: OFF -- a Farmstead guest is brought along by the host's save instead");
        return false;
    }
    Logf("wave sync ON  -- the Farmstead's waves roll from the host's dice on every machine%s",
         g_test_onward ? " (TEST: the host presses Onward by itself)" : "");
    return true;
}

} // namespace ddc
