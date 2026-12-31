// frame_hook.cpp -- the mod's heartbeat: everything it does each frame runs from here.
//
// One hook, located by string anchor rather than by address:
//
//   Darkest::UpdateLogicInternal   anchor "Darkest::UpdateLogicInternal"
//       The per-frame logic tick. Its `this` is the Darkest singleton, which is
//       how the mod gets hold of the object at all.
//
// Was mp_probe.cpp until 2026-11-10: it began as a probe of the engine's own
// multiplayer flag (Darkest::EnableMultiplayer, Darkest+0x34B -- a dead end, the
// mod never uses the engine's networking) and grew into the frame loop. The
// probe, its "flip" experiment and the heartbeat log line are gone; copies in
// research\removed_probes_2026-11-10.

#include "frame_hook.h"

#include <windows.h>

#include "wave_sync.h"
#include <windows.h>
#include <cstdio>
#include <cstring>
#include "../../third_party/minhook/include/MinHook.h"
#include "battle_probe.h"
#include "net.h"
#include "rng_probe.h"
#include "game_state.h"
#include "join.h"
#include "save_transfer.h"
#include "mod_check.h"
#include "movement.h"
#include "resync.h"
#include "monster_tooltip.h"
#include "retreat_probe.h"
#include "sync_barrier.h"
#include "storage_mode.h"
#include "log.h"
#include "resolve.h"
#include "tile_fight.h"
#include "trinket_sync.h"
#include "seats.h"
#include "effect_sync.h"
#include "item_sync.h"
#include "skill_select.h"
#include "shared_log.h"
#include "prop_ask.h"
#include "mute.h"
#include "crashinfo.h"
#include "camp_probe.h"

namespace ddc {
namespace {

constexpr const char* kTickAnchor = "Darkest::UpdateLogicInternal";

// void Darkest::UpdateLogicInternal(Darkest*, float dt) -- the frame's elapsed
// time arrives in xmm1 and is passed on to every update the engine runs from here
// (Raid::Update 0x612660 among them). 2026-10-23: this was declared (self) only;
// all the mod's work below ran before the original and overwrote xmm1, so the
// engine updated with a junk dt. Anything timed only by it stood still -- the
// Farmstead's "transition to the next area" countdown after Onward (WaveLogic
// +0x378, ticked in 0x50CA10) never ran out: the Farmstead softlock.
using TickFn = void(*)(uintptr_t self, float dt);
TickFn g_tick_original = nullptr;

volatile uintptr_t g_darkest = 0;      // the singleton, learned from the tick
unsigned long g_ticks = 0;

void __fastcall TickDetour(uintptr_t self, float dt) {
    g_darkest = self;
    ++g_ticks;
    CrashInfoOnGameThread();
    CrashStep("mod: before the engine update");

    CrashStep("mod: NetPoll");
    NetPoll();
    PollSharedLogs();
    PollPropAsk();
    CrashStep("mod: ApplyHostSeedIfPending");
    ApplyHostSeedIfPending();
    CrashStep("mod: PollBattleState");
    PollBattleState();
    CrashStep("mod: PollGameState");
    PollGameState();
    CrashStep("mod: PollJoin");
    PollSaveTransfer();
    PollJoin();
    CrashStep("mod: PollStorageMode");
    PollStorageMode();
    CrashStep("mod: SendModListIfHost");
    SendModListIfHost();
    CrashStep("mod: PollResync");
    PollResync();
    CrashStep("mod: PollTestFixDesync");
    PollTestFixDesync();
    CrashStep("mod: PollSyncBarrier");
    PollSyncBarrier();
    CrashStep("mod: PollMonsterTooltip");
    PollMonsterTooltip();
    CrashStep("mod: PollCamp");
    PollCamp();
    CrashStep("mod: PollMovement");
    PollMovement();

    CrashStep("engine: its own update");
    if (g_tick_original) g_tick_original(self, dt);

    // AFTER the game's own logic, never during it. Area::Enter loads assets
    // and rebuilds presentation; calling into that from the start of
    // UpdateLogicInternal is exactly how the rejoin crashed.
    //
    // The host's retreat too (2026-11-10): it ends the fight and walks the party
    // back into the previous area. Followed from the start of the frame, the guests
    // crashed 0.7 s later, intermittently, in the dungeon screen's creature list
    // (Darkest+0x731D87, +0x607A72): it still held the fight's freed creatures.
    CrashStep("mod: PollRetreatSync");
    PollRetreatSync();
    CrashStep("mod: ApplyPendingMove");
    ApplyPendingMove();
    CrashStep("mod: ApplyPendingPartyPos");
    ApplyPendingPartyPos();
    CrashStep("mod: ApplyPendingTileFight");
    ApplyPendingTileFight();
    CrashStep("mod: PollWaveSync");
    PollWaveSync();
    CrashStep("mod: PollTrinketSync");
    PollTrinketSync();
    CrashStep("mod: PollSeats");
    PollSeats();
    CrashStep("mod: PollItemSync");
    PollItemSync();
    CrashStep("mod: PollEffectSync");
    PollEffectSync();
    CrashStep("mod: PollSkillSelect");
    PollSkillSelect();
    PollMute();
    CrashStep("between frames (the engine drawing, input, sound)");
}

} // namespace

bool InstallFrameHook(const Resolver& res) {
    // Another hook may have brought MinHook up already; that is not an error.
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) {
        Logf("frame hook: MH_Initialize failed (%d) -- the mod cannot run", static_cast<int>(init));
        return false;
    }
    const uintptr_t tick = res.ResolveByStringAnchor(kTickAnchor);
    void* orig = nullptr;
    if (!tick || MH_CreateHook(reinterpret_cast<void*>(tick), reinterpret_cast<void*>(&TickDetour),
                               &orig) != MH_OK ||
        MH_EnableHook(reinterpret_cast<void*>(tick)) != MH_OK) {
        Logf("frame hook: could not hook Darkest::UpdateLogicInternal -- the mod cannot run");
        return false;
    }
    g_tick_original = reinterpret_cast<TickFn>(orig);
    Logf("frame hook ON  Darkest::UpdateLogicInternal rva=0x%llX",
         static_cast<unsigned long long>(tick - res.module_base()));
    return true;
}

uintptr_t DarkestInstance() { return g_darkest; }

} // namespace ddc
