#include "tile_fight.h"
#include "ini_gate.h"

#include <windows.h>
#include <cstdio>
#include <cstring>

#include "MinHook.h"
#include "battle_probe.h"
#include "controller.h"
#include "dd_offsets.h"
#include "game_state.h"
#include "effect_sync.h"
#include "log.h"
#include "movement.h"
#include "net.h"
#include "resolve.h"
#include "wave_sync.h"

namespace ddc {
namespace {

constexpr ptrdiff_t kHandleTileContents = 0x772F20;  // RaidDisplay::HandleTileContents
constexpr ptrdiff_t kRaidDisplayUpdate  = 0x75A530;  // RaidDisplay::Update(this, float dt)
constexpr ptrdiff_t kHandleStepOnNewTile = 0x774CC0; // RaidDisplay::HandleStepOnNewTile
constexpr ptrdiff_t kTorchDrainPerStep   = 0x6159A0; // Raid per-step torch drain
constexpr ptrdiff_t kTile_Stride = 200;               // Area+0x00 content records
constexpr ptrdiff_t kTile_Type = 0xA0;
constexpr ptrdiff_t kRaidDisplay_StepTile = 0x40C8;  // the tile the last step recorded
constexpr ptrdiff_t kRaid_PartyBegin = 0x08;          // the party's hero actors
constexpr ptrdiff_t kRaid_PartyEnd   = 0x10;
constexpr ptrdiff_t kActor_PosX = 0xA64;              // where the hero stands
constexpr ptrdiff_t kActor_PosY = 0xA68;
constexpr ptrdiff_t kRaid_Torch = 0x5F14;             // float, saved as "torchlight"
constexpr ptrdiff_t kRaid_PartyPos = 0x294;           // float, the party's place in the area

// The content types HandleTileContents hands to the encounter starter (the
// switch in rva 0x7707D0). Everything else -- curios, traps, obstacles -- has
// its own prompt UI and is not replayed here.
bool IsFightType(int t) {
    return t == 1 || t == 2 || t == 6 || t == 10 || t == 11 || t == 12;
}

using HandleFn = uint64_t (*)(uintptr_t ui, uintptr_t tile, uint32_t knowledge);
HandleFn g_orig = nullptr;

// THE CONDITIONAL ENCOUNTER (2026-12-07). A hallway fight can become The Collector
// (bag at least ~79% full) or the Shambler (darkness): dungeons\*\*.conditional.*.mash.
// Battle setup (rva 0x5A3FD0, called from the step handler at 0x773458) asks the
// picker at 0x5F7910, which rolls the chooser below ONLY while the tile's stored
// pick (+0xA4) is -1, then the step handler writes the pick back to +0xA4 (0x773465)
// -- the value a saved game carries, which is why a guest that reloaded the host's
// save got The Collector. The chooser rolls on the RULES stream (0x2ADD250) from
// the bag's fill (Raid+0x23C over its slots) and the torch; neither is in step on
// a guest, so the host fought The Collector while both guests fought Deep Stingers.
// Host: note what its chooser did during the step. Guest: take the host's pick.
constexpr ptrdiff_t kConditionalChooser = 0x5F7250;  // (mash, type index, bool) -> entry or 0
constexpr ptrdiff_t kTile_ConditionalPick = 0xA4;    // int32, -1 = no conditional encounter
using ChooserFn = uintptr_t (*)(uintptr_t mash, int type_index, uint8_t flag);
ChooserFn g_chooser_orig = nullptr;
bool g_host_stepping = false;     // host: inside its own HandleTileContents
bool g_host_chooser_ran = false;  // host: the chooser ran during that step
bool g_guest_no_conditional = false;  // guest replay: the host rolled no conditional fight
using UpdateFn = void (*)(uintptr_t ui, float dt);
UpdateFn g_update_orig = nullptr;
// Six generic arguments: forwarding more than the function takes is harmless
// on x64, forwarding fewer is not.
using StepFn = uint64_t (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t);
StepFn g_step_orig = nullptr;
uintptr_t g_base = 0;
bool g_enabled = false;

// The screen object. HandleTileContents is a plain method and the screen has no
// RTTI entry of its own, so it is taken from the screen's own per-frame update.
uintptr_t g_ui = 0;
// Replayed, and this side's battle not live yet (TileFightOnItsWay).
static bool g_replayed_waiting = false;
bool g_replaying = false;

bool g_pending = false;
TileFightMsg g_msg{};
// The host has been seen in that fight since the tile arrived. A pending tile is
// kept until it is replayed or the host's fight is over -- however long this
// side takes to load (it was dropped after 15 s, then 45 s, and a slow load
// exceeded both).
bool g_host_seen_fighting = false;
// This side was already in a fight (an older one) when the tile arrived.
bool g_arrived_in_battle = false;

bool Read(uintptr_t at, void* out, size_t n) {
    __try {
        memcpy(out, reinterpret_cast<const void*>(at), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

uintptr_t Raid() {
    uintptr_t r = 0;
    Read(g_base + off::kGlobal_Raid, &r, sizeof(r));
    return r;
}

uintptr_t AreaAt(int index) {
    const uintptr_t raid = Raid();
    uintptr_t b = 0, e = 0;
    if (!raid || !Read(raid + off::kRaid_AreaVector, &b, 8) ||
        !Read(raid + off::kRaid_AreaVectorEnd, &e, 8)) return 0;
    if (index < 0 || b + static_cast<size_t>(index) * 8 >= e) return 0;
    uintptr_t a = 0;
    Read(b + static_cast<size_t>(index) * 8, &a, 8);
    return a;
}

// Which area owns this tile, and which record it is: found by address, since a
// tile lives inside exactly one area's content vector.
bool Locate(uintptr_t tile, int32_t* area_index, int32_t* tile_index, uintptr_t* area_out) {
    for (int i = 0; i < off::kRaid_AreaVectorMax; ++i) {
        const uintptr_t a = AreaAt(i);
        if (!a) return false;
        uintptr_t b = 0, e = 0;
        if (!Read(a, &b, 8) || !Read(a + 8, &e, 8) || !b || e < b) continue;
        if (tile >= b && tile < e && (tile - b) % kTile_Stride == 0) {
            *area_index = i;
            *tile_index = static_cast<int32_t>((tile - b) / kTile_Stride);
            if (area_out) *area_out = a;
            return true;
        }
    }
    return false;
}

void AreaNameOf(uintptr_t area, char* out, size_t n) {
    out[0] = '\0';
    if (area && Read(area + off::kArea_Name, out, n - 1)) out[n - 1] = '\0';
}

// The party's hero actors, in the raid's own order.
int PartyActors(uintptr_t* out, int cap) {
    const uintptr_t raid = Raid();
    uintptr_t b = 0, e = 0;
    if (!raid || !Read(raid + kRaid_PartyBegin, &b, 8) || !Read(raid + kRaid_PartyEnd, &e, 8) ||
        !b || e < b) return 0;
    int n = 0;
    for (uintptr_t p = b; p < e && n < cap; p += 8) {
        uintptr_t a = 0;
        if (Read(p, &a, 8) && a) out[n++] = a;
    }
    return n;
}

void UpdateDetour(uintptr_t ui, float dt) {
    if (ui && ui != g_ui) {
        g_ui = ui;
        Logf("tile fight: raid screen is %p", reinterpret_cast<void*>(ui));
    }
    g_update_orig(ui, dt);
}

// THE GUEST DOES NOT TAKE STEPS. Its party is moved along the host's path, and
// its screen then processed each step itself: HandleStepOnNewTile springs traps
// and obstacles through HandleTrapOrObstacleTile BEFORE it ever reaches
// HandleTileContents, so blocking tile contents let a trap cost a hero 18
// stress on the guest only. Every step event -- traps, obstacles, curios,
// hunger checks, fights -- is the host's; fights reach the guest by replay,
// position / torch / HP / stress by sync.
uint64_t StepDetour(uintptr_t a1, uintptr_t a2, uintptr_t a3, uintptr_t a4,
                    uintptr_t a5, uintptr_t a6) {
    if (CurrentRole() == Role::Guest && NetPeerConnected() && !g_replaying &&
        CurrentGameState() == 8) {
        // The engine retries the step every frame while this refuses it, so say it
        // once per tile rather than every 5 s for as long as the party stands there.
        static uintptr_t said_tile = ~static_cast<uintptr_t>(0);
        if (a2 != said_tile) {
            said_tile = a2;
            Logf("tile fight: guest's own step onto tile %d ignored -- traps, "
                 "curios, hunger and fights come from the host", static_cast<int>(a2));
        }
        // BUT THE STEP IS OVER (2026-10-22). The screen keeps the party's tile at
        // RaidDisplay+0x40C8 and calls this every frame while the party's tile
        // differs; the handler's last act (0x774950) records it. Refused, it was
        // never recorded, so the step stayed pending -- and a corridor fight
        // replayed from the host then never left creation: the battle sat at
        // bs_create with the screen back in exploring (2), not battle (4), and the
        // host waited on the guest's first hero turn for good (reproduced in the
        // second fight of a run, coPQ tile 2). The tile is recorded here, as the
        // engine records it; nothing on it is handled and no step event fires.
        __try {
            if (a1 && a2 < 64)   // a tile index: corridors hold a handful
                *reinterpret_cast<volatile int32_t*>(a1 + kRaidDisplay_StepTile) = static_cast<int32_t>(a2);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        return 0;
    }
    // The host's step: effects it queues (traps, hunger) go to the guest too.
    const bool host = CurrentRole() == Role::Host;
    if (host) EffectSyncStepBegin();
    const uint64_t r = g_step_orig(a1, a2, a3, a4, a5, a6);
    if (host) EffectSyncStepEnd();
    return r;
}

// THE GUEST DOES NOT BURN TORCH EITHER.
//
// FUN_140606d40(Raid, tile) is the per-step torch drain (tile type -> amount, times
// the party's torch modifiers, applied through the engine's torch change). It has a
// second caller besides HandleStepOnNewTile -- FUN_140765c60, the walking update's
// "the party is on a new tile" -- so blocking the step handler never stopped it: the
// guest's position writes crossed tiles and drained its own torch (94 -> 88 -> 76
// while the host sat at 82). A room fight then began on the guest at 74 and on the
// host at 80, across the 75 threshold of light buffs such as
// TRINKET_lightabove_ACC_B1: the same 0.8575 hit roll hit on the host (chance 0.90)
// and missed on the guest (0.85), and the fight parted (2026-09-13). The host owns
// the light; the guest only ever takes it from the host.
using DrainFn = void (*)(uintptr_t raid, uintptr_t tile);
DrainFn g_drain_orig = nullptr;

void DrainDetour(uintptr_t raid, uintptr_t tile) {
    if (CurrentRole() == Role::Guest && NetPeerConnected()) {
        static unsigned long said = 0;
        if (said++ == 0) {
            Logf("tile fight: guest's own torch drain skipped -- the light comes from the host");
        }
        return;
    }
    if (g_drain_orig) g_drain_orig(raid, tile);
}

uintptr_t ChooserDetour(uintptr_t mash, int type_index, uint8_t flag) {
    if (g_host_stepping) g_host_chooser_ran = true;
    if (g_replaying && g_guest_no_conditional) {
        // The host's game rolled and got none: no roll here either -- the result
        // the engine's own chooser gives when nothing passes.
        Logf("tile fight: no conditional encounter (the host's roll got none) -- not "
             "rolled here");
        return 0;
    }
    uintptr_t r = g_chooser_orig(mash, type_index, flag);
    // DEVELOPER TEST ONLY ([diag] test_force_conditional=1, the host): ask again
    // until a conditional encounter passes, so a Collector fight comes as soon as
    // the bag qualifies instead of 3% of the time.
    static int force = -1;
    if (force < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        force = static_cast<int>(DdcIniInt("diag", "test_force_conditional", 0, ini));
    }
    if (force > 0 && g_host_stepping && !r) {
        int tries = 0;
        while (!r && tries < 2000) { r = g_chooser_orig(mash, type_index, flag); ++tries; }
        Logf("tile fight: DEVELOPER TEST -- conditional encounter asked %d more time(s): %s",
             tries, r ? "one passed" : "none can pass here");
    }
    return r;
}

uint64_t Detour(uintptr_t ui, uintptr_t tile, uint32_t knowledge) {
    if (ui) g_ui = ui;

    int type = 0;
    Read(tile + kTile_Type, &type, sizeof(type));

    // NOR DOES IT SPRING TRAPS OR OPEN CURIOS. Its party is moved onto the same
    // tiles the host walks, and its own screen then handled them independently:
    // a trap the guest "stepped on" cost stress on the guest only, and a curio
    // it opened made a hero bleed on the guest only. The host's outcome reaches
    // the guest through HP / stress / item sync; the guest never acts on a tile
    // itself. Empty tiles (0) and type 7 still pass -- the screen uses them for
    // its own walking state.
    if (CurrentRole() == Role::Guest && !g_replaying && NetPeerConnected() &&
        type != 0 && type != 7 && !IsFightType(type)) {
        static uintptr_t said = 0;
        if (said != tile) {
            said = tile;
            Logf("tile fight: guest's party is on a tile with content type %d (trap / "
                 "curio / obstacle) -- held; the host's outcome is synced instead", type);
        }
        return 0;
    }

    // THE GUEST DOES NOT START FIGHTS. Moved into a new corridor, its heroes
    // keep the x they had in the last one -- which can already be past the
    // fight tile -- so its own screen "stepped" on it four seconds before the
    // host, started the fight with the previous fight's seed, and used the tile
    // up: the host's replay then found type 7 there and was refused. Fights come
    // from the host; the guest's own step onto a fight tile is swallowed.
    //
    // ONLY WHEN THE HOST IS NOT FIGHTING. A save that leaves the party standing
    // on a fight tile resumes that fight on load, and the guest's screen then
    // makes this very call to start it properly -- blocking it left the guest's
    // fight half-built while the host fought. With the host in a battle, the
    // guest's own step is it catching up, not getting ahead.
    if (CurrentRole() == Role::Guest && !g_replaying && IsFightType(type) &&
        NetPeerConnected() && !PeerInBattle()) {
        static uintptr_t said = 0;
        if (said != tile) {
            said = tile;
            Logf("tile fight: guest's own party reached a fight tile (type %d) -- held; "
                 "the host starts fights", type);
        }
        return 0;
    }

    // Where the heroes stand, taken BEFORE the handler runs: the encounter
    // starter lines the party up from the lead hero's position, so this is the
    // position the fight will form around.
    TileFightMsg m{};
    if (IsFightType(type) && !g_replaying && CurrentRole() == Role::Host) {
        uintptr_t heroes[kTileFightHeroes] = {};
        const int n = PartyActors(heroes, kTileFightHeroes);
        for (int i = 0; i < n; ++i) {
            m.heroes[m.hero_count].guid = ActorGuid(heroes[i]);
            Read(heroes[i] + kActor_PosX, &m.heroes[m.hero_count].x, sizeof(float));
            Read(heroes[i] + kActor_PosY, &m.heroes[m.hero_count].y, sizeof(float));
            ++m.hero_count;
        }
        // Before the handler: starting the fight rewrites the record (it is
        // "used up"), and the guest needs it as it was when the host stepped.
        Read(tile, m.record, sizeof(m.record));
        Read(Raid() + kRaid_PartyPos, &m.party_pos, sizeof(m.party_pos));
    }

    const bool host_step = IsFightType(type) && !g_replaying && CurrentRole() == Role::Host;
    if (host_step) { g_host_stepping = true; g_host_chooser_ran = false; }
    const uint64_t r = g_orig(ui, tile, knowledge);
    if (host_step) {
        g_host_stepping = false;
        m.cond_index = -1;
        if (g_host_chooser_ran && Read(tile + kTile_ConditionalPick, &m.cond_index,
                                       sizeof(m.cond_index))) {
            m.cond_known = 1;
        }
    }

    if (g_replaying || !IsFightType(type)) return r;
    if (CurrentRole() != Role::Host || !NetPeerConnected()) return r;

    uintptr_t area = 0;
    if (!Locate(tile, &m.area_index, &m.tile_index, &area)) {
        Logf("tile fight: host handled a fight tile (type %d) that is in no area's "
             "content list -- not sent", type);
        return r;
    }
    m.type = type;
    m.knowledge = knowledge;
    Read(Raid() + kRaid_Torch, &m.torch, sizeof(m.torch));
    AreaNameOf(area, m.area_name, sizeof(m.area_name));
    SendTileFight(m);
    Logf("tile fight: host stepped on fight tile %d of \"%s\" (area %d, type %d), "
         "lead hero at x=%.1f -- telling the guest",
         m.tile_index, m.area_name, m.area_index, type,
         m.hero_count ? m.heroes[0].x : 0.0f);
    if (m.cond_known && m.cond_index >= 0) {
        Logf("tile fight: this fight is a conditional encounter (pick %d, e.g. The "
             "Collector) -- the guests fight the same one", m.cond_index);
    }
    return r;
}

// Stand each of this side's heroes where the host's stood, by guid (hero guids
// come from the saved roster and match across machines).
void PlaceHeroes(const TileFightMsg& m) {
    uintptr_t heroes[kTileFightHeroes] = {};
    const int n = PartyActors(heroes, kTileFightHeroes);
    int placed = 0;
    float before = 0.0f;
    for (int i = 0; i < n; ++i) {
        const unsigned guid = ActorGuid(heroes[i]);
        for (int k = 0; k < m.hero_count && k < kTileFightHeroes; ++k) {
            if (m.heroes[k].guid != guid) continue;
            if (placed == 0) Read(heroes[i] + kActor_PosX, &before, sizeof(before));
            // With the walk cleared, as the encounter starter does on the host: a hero
            // written to x alone kept walking from where it was, and the party's
            // position followed it back onto the tile before the fight's (2026-10-24).
            __try {
                if (StandHeroAt(heroes[i], m.heroes[k].x)) {
                    *reinterpret_cast<volatile float*>(heroes[i] + kActor_PosY) = m.heroes[k].y;
                    ++placed;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            break;
        }
    }
    Logf("tile fight: placed %d of %d hero(es) where the host's stood (lead x %.1f -> "
         "%.1f)", placed, n, before, m.hero_count ? m.heroes[0].x : 0.0f);
}

} // namespace

bool InstallTileFight(const Resolver& res, int enabled) {
    g_enabled = enabled != 0;
    if (!g_enabled) return false;
    g_base = res.module_base();
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) return false;
    void* fn = reinterpret_cast<void*>(g_base + kHandleTileContents);
    void* orig = nullptr;
    if (MH_CreateHook(fn, reinterpret_cast<void*>(&Detour), &orig) != MH_OK ||
        MH_EnableHook(fn) != MH_OK) {
        Logf("tile fight: could not hook HandleTileContents");
        return false;
    }
    g_orig = reinterpret_cast<HandleFn>(orig);
    void* upd = reinterpret_cast<void*>(g_base + kRaidDisplayUpdate);
    void* uorig = nullptr;
    if (MH_CreateHook(upd, reinterpret_cast<void*>(&UpdateDetour), &uorig) == MH_OK &&
        MH_EnableHook(upd) == MH_OK) {
        g_update_orig = reinterpret_cast<UpdateFn>(uorig);
    } else {
        Logf("tile fight: could not hook RaidDisplay::Update -- the guest will only "
             "know its screen if its own UI handles a tile");
    }
    void* step = reinterpret_cast<void*>(g_base + kHandleStepOnNewTile);
    void* sorig = nullptr;
    if (MH_CreateHook(step, reinterpret_cast<void*>(&StepDetour), &sorig) == MH_OK &&
        MH_EnableHook(step) == MH_OK) {
        g_step_orig = reinterpret_cast<StepFn>(sorig);
    } else {
        Logf("tile fight: could not hook HandleStepOnNewTile -- the guest may spring "
             "traps on its own");
    }
    void* drain = reinterpret_cast<void*>(g_base + kTorchDrainPerStep);
    void* dorig = nullptr;
    if (MH_CreateHook(drain, reinterpret_cast<void*>(&DrainDetour), &dorig) == MH_OK &&
        MH_EnableHook(drain) == MH_OK) {
        g_drain_orig = reinterpret_cast<DrainFn>(dorig);
    } else {
        Logf("tile fight: could not hook the per-step torch drain -- the guest's light "
             "may drift from the host's between updates");
    }
    void* ch = reinterpret_cast<void*>(g_base + kConditionalChooser);
    void* corig = nullptr;
    const uint8_t want[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x20, 0x55, 0x56, 0x57};
    if (memcmp(ch, want, sizeof(want)) != 0) {
        Logf("tile fight: the conditional encounter chooser is not where this build "
             "keeps it -- a Collector fight may differ between games");
    } else if (MH_CreateHook(ch, reinterpret_cast<void*>(&ChooserDetour), &corig) == MH_OK &&
               MH_EnableHook(ch) == MH_OK) {
        g_chooser_orig = reinterpret_cast<ChooserFn>(corig);
    } else {
        Logf("tile fight: could not hook the conditional encounter chooser -- a Collector "
             "fight may differ between games");
    }
    Logf("tile fight ON -- host forwards the fight tiles it steps on; the guest "
         "replays them on its own raid screen");
    return true;
}

void OnPeerTileFight(const TileFightMsg& m) {
    if (CurrentRole() != Role::Guest) return;
    // ONE SLOT IS RIGHT (checked 2026-10-22): the host cannot step on a fight
    // tile while it is in a fight, so a newer one means the host's older fight
    // has been fought and is over -- there is nothing left of it to join.
    if (g_pending) {
        Logf("tile fight: the host's fight on tile %d of \"%s\" is over before this "
             "game reached it; going to its next one (tile %d of \"%s\")",
             g_msg.tile_index, g_msg.area_name, m.tile_index, m.area_name);
    }
    g_msg = m;
    g_msg.area_name[sizeof(g_msg.area_name) - 1] = '\0';
    if (g_msg.hero_count > kTileFightHeroes) g_msg.hero_count = kTileFightHeroes;
    g_pending = true;
    g_host_seen_fighting = false;
    const int bs = OwnBattleState();
    g_arrived_in_battle = bs >= 5 && bs < off::kBattleStateCount;
}

// ONE-SHOT: what a hero's equipped trinket record looks like. Hero::SwapTrinket
// (rva 0x5D3590) walks Hero+0x1288..0x1290 in 0x5A8-byte records, matching a
// type at +0x44 and a slot index at +0x88, and identifies trinkets by a hash of
// their name. Syncing trinkets needs the name and slot offsets of a live record;
// one dump of every hero on both sides shows them.
void DumpTrinketsOnce() {
    static bool done = false;
    if (done || CurrentGameState() != 8) return;
    uintptr_t heroes[kTileFightHeroes] = {};
    const int n = PartyActors(heroes, kTileFightHeroes);
    if (n == 0) return;
    done = true;
    for (int h = 0; h < n; ++h) {
        uintptr_t b = 0, e = 0;
        Read(heroes[h] + 0x1288, &b, 8);
        Read(heroes[h] + 0x1290, &e, 8);
        const int items = (b && e > b) ? static_cast<int>((e - b) / 0x5A8) : 0;
        LogV("TRINKETS hero guid=%u: %d item record(s)", ActorGuid(heroes[h]), items);
        for (int i = 0; i < items && i < 4; ++i) {
            const uintptr_t it = b + static_cast<size_t>(i) * 0x5A8;
            for (size_t o = 0; o < 0x100; o += 16) {
                unsigned char x[16] = {};
                if (!Read(it + o, x, 16)) break;
                char hex[64] = {}, asc[20] = {};
                for (int k = 0; k < 16; ++k) {
                    sprintf_s(hex + k * 3, sizeof(hex) - static_cast<size_t>(k) * 3, "%02X ", x[k]);
                    asc[k] = (x[k] >= 32 && x[k] < 127) ? static_cast<char>(x[k]) : '.';
                }
                LogV("   item%d+0x%03zX  %s |%s|", i, o, hex, asc);
            }
        }
    }
}

// The host's tile record against ours, 8 bytes at a time. Pairs that are both
// pointers (process-specific, always different) are skipped; everything else
// that differs is named -- that is what says why the two maps drifted.
void LogTileDiff(uintptr_t tile, const uint8_t* host) {
    uint8_t mine[kTileRecordBytes] = {};
    if (!Read(tile, mine, sizeof(mine))) return;
    int shown = 0;
    for (int o = 0; o + 8 <= kTileRecordBytes; o += 8) {
        uint64_t a = 0, h = 0;
        memcpy(&a, mine + o, 8);
        memcpy(&h, host + o, 8);
        if (a == h) continue;
        const bool ptrs = a > 0x10000000000ull && a < 0x800000000000ull &&
                          h > 0x10000000000ull && h < 0x800000000000ull;
        if (ptrs) continue;
        uint32_t a0 = 0, a1 = 0, h0 = 0, h1 = 0;
        memcpy(&a0, mine + o, 4); memcpy(&a1, mine + o + 4, 4);
        memcpy(&h0, host + o, 4); memcpy(&h1, host + o + 4, 4);
        Logf("   tile+0x%02X  here %08X %08X   host %08X %08X", o, a0, a1, h0, h1);
        if (++shown == 20) break;
    }
    if (!shown) Logf("   (only pointers differ)");
}

// Replayed, and this side's battle not live yet: the engine may take a frame or
// a screen transition to start it. Over when it goes live or the host's ends.

bool TileFightOnItsWay() {
    if (g_replayed_waiting) {
        if (BattleIsLive() || !PeerInBattle()) g_replayed_waiting = false;
        else return true;
    }
    if (!g_enabled || !g_pending) return false;
    if (AreaMoveOnItsWay()) return true;
    const uintptr_t raid = Raid();
    uintptr_t here = 0;
    if (!raid || !Read(raid + off::kRaid_CurrentArea, &here, 8)) return false;
    return here && here == AreaAt(g_msg.area_index);
}

// A FIGHT THAT CANNOT START HERE, PROVEN (2026-10-22). The encounter starter puts
// the raid screen into "Battle!" (3) BEFORE it creates the battle, and the screen
// goes on to 4; a battle sits in its creation states (1-4) only while the screen
// takes it there. A battle in those states under a screen that is back to
// exploring (2) is never advanced by the engine -- the guest reported itself busy
// and the host waited on it for good. So say so and ask the host for the fight.
// Once per stuck battle; the reload that follows clears it.
constexpr ptrdiff_t kRaidDisplay_State = 0x40B0;
constexpr int kDisplayExploring = 2;

void CheckFightStuckInCreation() {
    static bool asked = false;
    // WENT BACK, not "has not left yet": the screen must be seen away from exploring
    // for this fight first. A fight this game's own engine started read "exploring"
    // 30 ms after it was created -- the screen had not switched yet -- and both
    // guests of the 2026-10-23 hand test were sent to reload a fight that was fine.
    static bool left_exploring = false;
    if (CurrentRole() != Role::Guest || !NetPeerConnected() || !g_ui) return;
    const int bs = OwnBattleState();
    if (bs < 1 || bs > 4) {
        asked = false;
        left_exploring = false;
        return;
    }
    int display = -1;
    if (asked || !Read(g_ui + kRaidDisplay_State, &display, sizeof(display))) return;
    if (display != kDisplayExploring) {
        left_exploring = true;
        return;
    }
    if (!left_exploring) return;
    asked = true;
    Logf("tile fight: this game's fight was created (battle state %d) but its screen went "
         "back to exploring, so the fight can never start here -- asking the host to send "
         "it again (FIX DESYNC)", bs);
    SendResyncRequest(ResyncReason::TileFight);
}

void ApplyPendingTileFight() {
    DumpTrinketsOnce();
    CheckFightStuckInCreation();
    if (!g_enabled || !g_pending || !g_orig) return;
    if (PeerInBattle()) {
        g_host_seen_fighting = true;
    } else if (g_host_seen_fighting || !NetPeerConnected()) {
        Logf("tile fight: tile %d of \"%s\" was never replayed and the host's fight is "
             "over -- dropped (%s)", g_msg.tile_index, g_msg.area_name,
             !g_ui ? "this side's raid screen was never seen"
                   : "this side never reached that area");
        g_pending = false;
        return;
    }
    if (CurrentGameState() != 8) return;
    if (WaveFightMustWait()) {
        static bool said = false;
        if (!said) {
            said = true;
            Logf("tile fight: the host's wave fight waits until this game has arrived in "
                 "the new area");
        }
        return;
    }
    // This side's OWN fight decides, not BattleIsLive(). A battle genuinely under
    // way (past its screen transition, state 5+) is left alone; one that is
    // absent or stalled in creation is what the replay is for.
    {
        const int bs = OwnBattleState();
        const bool live = bs >= 5 && bs < off::kBattleStateCount;
        // THAT FIGHT IS UNDER WAY HERE WITHOUT THE REPLAY (2026-10-24). A guest that
        // loaded the fight from the host's save (a mid-fight save point; a rejoin)
        // or whose own engine started it kept the tile, and the frame its fight
        // ended the host still read as fighting -- so the "host's fight is over"
        // drop above was missed and the replay started the Necromancer fight a
        // second time on that guest alone (the tile read type 0 here, fought, and
        // "the host's tile wins" put the fight back). A fight that goes live in the
        // tile's area after the tile arrived is the host's fight: the tile is used.
        // One that was already live when it arrived is an older fight still ending.
        if (live && !g_arrived_in_battle) {
            const uintptr_t raid = Raid();
            uintptr_t here = 0;
            if (raid && Read(raid + off::kRaid_CurrentArea, &here, 8) && here &&
                here == AreaAt(g_msg.area_index)) {
                Logf("tile fight: tile %d of \"%s\" -- this game is already in that fight "
                     "(loaded with it, or started it itself); nothing to replay",
                     g_msg.tile_index, g_msg.area_name);
                g_pending = false;
                return;
            }
        }
        if (!live) g_arrived_in_battle = false;
        if (live) return;
        static int said = -1;
        if (bs >= 1 && bs <= 4 && said != bs) {
            said = bs;
            Logf("tile fight: this side's battle is stalled at state %d (created, "
                 "no screen transition) -- replaying the tile to start it properly", bs);
        }
    }
    if (!g_ui) return;   // not seen yet; the limit above reports it

    const uintptr_t area = AreaAt(g_msg.area_index);
    char nm[16] = {};
    AreaNameOf(area, nm, sizeof(nm));
    if (!area || strcmp(nm, g_msg.area_name) != 0) {
        Logf("tile fight: REFUSING -- area %d here is \"%s\", the host's is \"%s\"",
             g_msg.area_index, nm, g_msg.area_name);
        g_pending = false;
        return;
    }
    // Stand in that area first: the area move may still be on its way.
    const uintptr_t raid = Raid();
    uintptr_t here = 0;
    Read(raid + off::kRaid_CurrentArea, &here, 8);
    if (here != area) return;

    uintptr_t b = 0, e = 0;
    Read(area, &b, 8);
    Read(area + 8, &e, 8);
    // A negative index wrapped below the array and passed `tile >= e` (security review 2026-12-09:
    // a host could make a guest write 5 values anywhere below the tile vector).
    const uintptr_t tile = g_msg.tile_index >= 0 ? b + static_cast<size_t>(g_msg.tile_index) * kTile_Stride : 0;
    int type = -1;
    if (!b || g_msg.tile_index < 0 || tile < b || tile + kTile_Stride > e ||
        !Read(tile + kTile_Type, &type, sizeof(type))) {
        Logf("tile fight: REFUSING -- tile %d of \"%s\" does not exist here",
             g_msg.tile_index, nm);
        g_pending = false;
        return;
    }
    // DEVELOPER TEST ONLY ([diag] test_tile_mismatch=1, a guest): make this side's
    // copy of the tile look like the one that kept three guests out of a corridor
    // fight on 2026-10-10 -- some other content, already walked over -- so the
    // "host's tile wins" road below is taken on demand. =2: the same, with the
    // fix for it left out.
    static int test_mismatch = -1;
    if (test_mismatch < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        test_mismatch = static_cast<int>(DdcIniInt("diag", "test_tile_mismatch", 0, ini));
    }
    if (test_mismatch > 0 && type == g_msg.type && IsFightType(type)) {
        __try {
            *reinterpret_cast<volatile int32_t*>(tile + 0x50) = 0x3072A60D;
            *reinterpret_cast<volatile int32_t*>(tile + 0x54) = -1;
            *reinterpret_cast<volatile int32_t*>(tile + 0x58) = 7;
            *reinterpret_cast<volatile int32_t*>(tile + kTile_Type) = 7;
            type = 7;
            Logf("tile fight: DEVELOPER TEST -- this side's tile %d made into used, "
                 "different content before the host's is compared", g_msg.tile_index);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    if (type != g_msg.type) {
        // THE HOST'S TILE WINS. Refusing left the guest outside a fight the host
        // was already in -- nothing to control, nothing to sync, FIX DESYNC the
        // only way out. The encounter starter reads the type and four scalar
        // fields, so those are taken from the host; the diff says why they
        // differed.
        Logf("tile fight: tile %d of \"%s\" is type %d here, the host's was %d -- the "
             "maps disagree; taking the host's tile. Differences:",
             g_msg.tile_index, nm, type, g_msg.type);
        LogTileDiff(tile, g_msg.record);
        if (!IsFightType(g_msg.type)) {
            g_pending = false;
            return;
        }
        // 0x50 AS WELL (2026-10-10). Each game fills a corridor with its own
        // contents when its party arrives, so the tile here may have been
        // something else entirely: it then carries that thing's id at +0x50
        // (3072A60D that day, where the host's fight tile has 0). With the id left
        // in, the replay below returned "handled" and no fight began -- three
        // guests stood in the corridor while the host fought.
        static const int kFields[] = {0x50, 0x54, 0x58, 0xA4, 0xA8};
        __try {
            for (int f : kFields) {
                if (f == 0x50 && test_mismatch == 2) continue;
                int32_t v = 0;
                memcpy(&v, g_msg.record + f, sizeof(v));
                *reinterpret_cast<volatile int32_t*>(tile + f) = v;
            }
            *reinterpret_cast<volatile int32_t*>(tile + kTile_Type) = g_msg.type;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            Logf("tile fight: could not write the host's tile -- REFUSING");
            g_pending = false;
            return;
        }
        type = g_msg.type;
    }

    g_pending = false;
    PlaceHeroes(g_msg);
    // Where the party stands along the corridor, as on the host when it stepped: the
    // battle screen checks the tile under this the frame after the fight starts.
    {
        float mine = 0.0f;
        const uintptr_t slot = raid + kRaid_PartyPos;
        if (Read(slot, &mine, sizeof(mine)) && mine != g_msg.party_pos) {
            __try {
                *reinterpret_cast<volatile float*>(slot) = g_msg.party_pos;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
            Logf("tile fight: party position %.1f -> %.1f to stand where the host stepped",
                 mine, g_msg.party_pos);
        }
    }
    // The light the host fought in, before anything is rolled.
    {
        // Through the engine's torch change, so the heroes' light buffs follow
        // (see SetTorchLikeEngine in movement.cpp).
        float mine = 0.0f;
        if (!SetTorchLikeEngine(g_msg.torch, &mine)) {
            Read(raid + kRaid_Torch, &mine, sizeof(mine));
            Logf("tile fight: could not set the torch the engine's way (%.1f -> %.1f)", mine,
                 g_msg.torch);
        }
        if (mine != g_msg.torch) {
            Logf("tile fight: torchlight %.1f -> %.1f to match the host at the step",
                 mine, g_msg.torch);
        }
    }
    // THE STEP ONTO THIS TILE IS OVER, as it is on the host (2026-10-24). PlaceHeroes
    // has just stood the party on the fight tile -- at walking speed 600 the guest
    // trails the host by ~15 and is still on the tile before -- so the screen saw a
    // new tile with its step not yet recorded (RaidDisplay+0x40C8, see StepDetour)
    // and handled that step on the next frame, which put a corridor fight's screen
    // back to exploring: both guests' fights stuck in creation while the host
    // fought (coPQ, 3 players). The host's step records the tile before its fight
    // is under way (0x774950, the step handler's last act); so does this.
    {
        int32_t was = -1;
        Read(g_ui + kRaidDisplay_StepTile, &was, sizeof(was));
        if (was != g_msg.tile_index) {
            __try {
                *reinterpret_cast<volatile int32_t*>(g_ui + kRaidDisplay_StepTile) =
                    g_msg.tile_index;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
            Logf("tile fight: this side's last step was tile %d -- the party now stands on "
                 "the fight tile %d, recorded as stepped on", was, g_msg.tile_index);
        }
    }
    // The host's conditional encounter: its pick goes where the engine keeps it
    // (and where a saved game puts it back), so the battle setup uses it instead of
    // rolling; "none" makes the chooser stand down for this replay.
    g_guest_no_conditional = false;
    if (g_msg.cond_known) {
        int32_t mine = -1;
        Read(tile + kTile_ConditionalPick, &mine, sizeof(mine));
        if (g_msg.cond_index >= 0) {
            if (mine != g_msg.cond_index) {
                __try {
                    *reinterpret_cast<volatile int32_t*>(tile + kTile_ConditionalPick) =
                        g_msg.cond_index;
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                }
            }
            Logf("tile fight: the host's fight here is a conditional encounter (pick %d, "
                 "e.g. The Collector) -- this game fights the same one", g_msg.cond_index);
        } else if (mine < 0) {
            g_guest_no_conditional = g_chooser_orig != nullptr;
        }
    }
    g_replaying = true;
    uint64_t r = 0;
    __try {
        r = g_orig(g_ui, tile, g_msg.knowledge);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("tile fight: replaying the tile raised an exception");
    }
    g_replaying = false;
    g_guest_no_conditional = false;
    g_replayed_waiting = true;
    Logf("tile fight: replayed tile %d of \"%s\" (type %d) on this side's raid screen "
         "-> %llu", g_msg.tile_index, nm, type, static_cast<unsigned long long>(r));
}

} // namespace ddc
