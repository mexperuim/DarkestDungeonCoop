// effect_sync.cpp -- curio and trap effects follow the host.
//
// THE GAP. The guest never processes its own steps (tile_fight.cpp refuses them:
// traps, curios, hunger and fights come from the host) and never interacts with
// curios. HP and stress follow the host by value (PartyState), but the EFFECTS
// behind them did not: a bleed or blight from a curio or a trap, a curio's buff
// or debuff, existed on the host's hero only -- so the next fight started with
// a DOT ticking on one machine, or a +ACC buff on one side's hero.
//
// THE SEAM. Every such effect goes through one engine function:
//
//   Raid::QueueEffect (0x60B400)(raid, target, source, Effect*, seed, flag,
//                                float 1.0, int, int)
//
// which pushes {source guid, target guid, effect, seed, ...} onto a queue at
// Raid+0x52D0; Raid::ProcessEffectQueue (0x60BD40) then applies each one
// ("Raid: Failed to apply effect that is by guid:%d and for guid:%d").
// CurioInteractionEffectResult::Apply (0x4B2CC0) is the whole curio case in
// three lines: seed = draw(RNG); QueueEffect(raid, hero, hero, effect, seed, 0,
// 1.0, 0, 0); ProcessEffectQueue(raid).
//
// WHAT CROSSES THE WIRE: the arguments, with the Effect named rather than
// pointed at (Effect+0 is its name -- the curio's text builder prints it with
// %s) and the SEED -- so the guest's application rolls exactly what the host's
// did, whatever the guest's own RNG says. The guest finds its own Effect by
// name through the engine's lookup (0x4F3E50, "Could not find effect \"%s\"")
// and calls QueueEffect + ProcessEffectQueue exactly as the curio code does.
//
// WHAT DOES NOT: only effects queued INSIDE the host's curio apply or step
// handler are forwarded. The guest replays camping skills and item uses through
// the engine itself, and those queue their own effects on the guest; forwarding
// every QueueEffect would apply those twice. Fights are excluded: battle effects
// follow from the replayed actions.

#include "effect_sync.h"
#include "mem.h"
#include "ini_gate.h"

#include <windows.h>
#include <cstdio>
#include <cstring>

#include "MinHook.h"
#include "battle_probe.h"
#include "controller.h"
#include "dd_offsets.h"
#include "game_state.h"
#include "log.h"
#include "net.h"
#include "resolve.h"

namespace ddc {
using namespace off;   // dd_offsets.h
namespace {

// TRAPS. A trap stepped on opens the event overlay; the outcome runs
// later, from the overlay's closures, outside the host's step -- so its effects
// were never forwarded: "Lurker Trap Debuff 1" (-SPD) sat on the host's Espec
// only, the next fight's initiative parted (rooM, 3 players) and a reload was
// needed. Probed: both reach Raid::QueueEffect through 0x60B510.
//   0x70ECC0  the trap goes off on a hero: torch change (+0x58C), damage (+0x588),
//             then the trap's effect list (+0x630..0x638) queued for that hero
//   0x714B80  the trap is disarmed: its reward effects (+0x618..0x620)
// Torch and HP follow the host by value already; the effects are bracketed here
// like a curio's.
const unsigned char kTrapTriggeredPrologue[] = {0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x56, 0x41,
                                                0x57, 0x48, 0x8D, 0x6C, 0x24, 0xD1};
const unsigned char kTrapDisarmedPrologue[]  = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74,
                                                0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20};
// ProcessEffectQueue rolls from Raid+0x4B88 when Raid+0x4B20 != 0, else from the
// global Rules stream (0x2ADD250). An RngStream's state is the int at +0x08.
// THE PER-STEP DOT TICK. HandleStepOnNewTile loops over the party
// (Raid+0x08..0x10) calling 0x60A350(raid, hero, flag, &0x2AB6AE0) -- which rolls
// from the same Raid stream and reaches the bleed/poison tick display (0x778650,
// "/general/status/bleed_dot"). It spends the DOT's DURATION. The guest refuses its
// own steps, so its copy of a blight kept its full duration and ticked one more
// round in the next fight: the fight ended 2 HP apart (HP itself is synced by
// value; duration is not). Forwarded like effects: only calls inside the host's
// step, with the stream state, replayed through the same function.

using QueueFn = void (*)(uintptr_t raid, uintptr_t target, uintptr_t source, uintptr_t effect,
                         int32_t seed, uint8_t flag, uint32_t p7, uint32_t p8, uint32_t p9);
using ProcessFn = void (*)(uintptr_t raid);
using CurioApplyFn = void (*)(uintptr_t self);
using FindFn = uintptr_t (*)(uintptr_t unused, const char* name);

QueueFn g_queue_orig = nullptr;
ProcessFn g_process_orig = nullptr;
using DotTickFn = void (*)(uintptr_t raid, uintptr_t hero, uintptr_t flag, uintptr_t global);
DotTickFn g_dot_orig = nullptr;
constexpr int kDotPending = 16;
DotTickMsg g_dots[kDotPending] = {};
int g_dot_count = 0;
CurioApplyFn g_curio_orig = nullptr;
CurioApplyFn g_trap_hit_orig = nullptr;
CurioApplyFn g_trap_disarm_orig = nullptr;
int g_forwarded = 0;        // host: effects sent since the host last processed its queue
uintptr_t g_base = 0;
bool g_enabled = false;
int g_capture = 0;          // > 0 while the host is inside a curio apply or a step
bool g_replaying = false;

constexpr int kPending = 16;
EffectApplyMsg g_pending[kPending] = {};
int g_pending_count = 0;
bool g_process_ready = false;   // guest: the host has processed; apply with its roll
EffectProcessMsg g_process = {};
DWORD g_pending_since = 0;

// EVERYTHING FROM THE HOST, IN THE ORDER IT CAME. The effects, the
// roll they were processed with and the DOT ticks used to be kept apart: effects in
// a list, the roll in ONE slot, ticks in another list. Two host steps arriving
// before this game's next frame -- easy over a slow connection -- applied every
// effect of both with the SECOND step's roll, and the ticks out of place. Now each
// roll takes exactly the effects queued before it.
enum class EvKind : uint8_t { Apply, Process, Dot };
struct Ev {
    EvKind kind;
    EffectApplyMsg apply;
    EffectProcessMsg process;
    DotTickMsg dot;
};
constexpr int kEvents = 64;
Ev g_events[kEvents] = {};
int g_event_count = 0;

void PushEvent(const Ev& e) {
    if (g_event_count >= kEvents) {
        Logf("effect sync: more than %d curio/step results are waiting -- one is lost and "
             "the heroes may differ from the host's (FIX DESYNC mends it)", kEvents);
        return;
    }
    g_events[g_event_count++] = e;
}

void PopEvents(int n) {
    for (int i = n; i < g_event_count; ++i) g_events[i - n] = g_events[i];
    g_event_count -= n;
}

uintptr_t Raid() {
    uintptr_t r = 0;
    SafeCopy(g_base + off::kGlobal_Raid, &r, sizeof(r));
    return r;
}

uintptr_t HeroByGuid(unsigned guid) {
    const uintptr_t raid = Raid();
    uintptr_t b = 0, e = 0;
    if (!raid || !guid || !SafeCopy(raid + kRaid_PartyBegin, &b, 8) ||
        !SafeCopy(raid + kRaid_PartyEnd, &e, 8) || !b || e < b) return 0;
    for (uintptr_t p = b; p < e; p += 8) {
        uintptr_t a = 0;
        if (SafeCopy(p, &a, 8) && a && ActorGuid(a) == guid) return a;
    }
    return 0;
}

// Effect+0 is the effect's name. Accept it only as a short printable string.
bool EffectName(uintptr_t effect, char* out, size_t cap) {
    char tmp[64] = {};
    if (!effect || !SafeCopy(effect, tmp, sizeof(tmp) - 1)) return false;
    size_t n = 0;
    while (n < sizeof(tmp) - 1 && tmp[n]) {
        if (tmp[n] < 0x20 || tmp[n] > 0x7E) return false;
        ++n;
    }
    if (n == 0 || n >= cap) return false;
    memcpy(out, tmp, n + 1);
    return true;
}

void QueueDetour(uintptr_t raid, uintptr_t target, uintptr_t source, uintptr_t effect,
                 int32_t seed, uint8_t flag, uint32_t p7, uint32_t p8, uint32_t p9) {
    if (g_capture > 0 && !g_replaying && CurrentRole() == Role::Host && NetPeerConnected() &&
        !BattleIsLive()) {
        EffectApplyMsg m{};
        if (EffectName(effect, m.name, sizeof(m.name))) {
            m.target = target ? ActorGuid(target) : 0;
            m.source = source ? ActorGuid(source) : 0;
            m.seed = seed;
            m.flag = flag;
            m.p7 = p7;
            m.p8 = p8;
            m.p9 = p9;
            SendEffectApply(m);
            ++g_forwarded;
            Logf("effect sync: host's hero guid=%u got \"%s\" -- telling the guest",
                 m.target, m.name);
        } else {
            Logf("effect sync: host queued an effect whose name could not be read -- not sent");
        }
    }
    g_queue_orig(raid, target, source, effect, seed, flag, p7, p8, p9);
}

// The stream ProcessEffectQueue is about to roll from, chosen by its own rule.
uintptr_t ProcessStream(uintptr_t raid, bool* raid_stream) {
    int32_t select = 0;
    SafeCopy(raid + kRaid_StreamSelect, &select, sizeof(select));
    if (raid_stream) *raid_stream = select != 0;
    return select != 0 ? raid + kRaid_Stream : g_base + kRngStream;
}

// THE ROLL IS THE PROCESSOR'S, NOT THE SEED'S. The first live test gave a hero
// "Blight 1" on both machines and the fight parted two HP apart: the processor
// rolls the chance and the hero's resistance from its own RNG stream, so the
// host's Crusader resisted and the guest's did not. So when the host processes
// a queue holding forwarded effects, that stream's state goes to the guest too.
void ProcessDetour(uintptr_t raid) {
    if (g_forwarded > 0 && !g_replaying && CurrentRole() == Role::Host && raid) {
        EffectProcessMsg m{};
        bool rs = false;
        const uintptr_t stream = ProcessStream(raid, &rs);
        SafeCopy(stream + kStream_State, &m.stream_state, sizeof(m.stream_state));
        m.used_raid_stream = rs ? 1 : 0;
        SendEffectProcess(m);
        g_forwarded = 0;
    }
    g_process_orig(raid);
}

void DotTickDetour(uintptr_t raid, uintptr_t hero, uintptr_t flag, uintptr_t global) {
    if (g_capture > 0 && !g_replaying && CurrentRole() == Role::Host && NetPeerConnected() &&
        !BattleIsLive() && raid && hero) {
        DotTickMsg m{};
        m.hero = ActorGuid(hero);
        m.flag = static_cast<uint8_t>(flag & 0xFF);
        SafeCopy(ProcessStream(raid, nullptr) + kStream_State, &m.stream_state, sizeof(m.stream_state));
        SendDotTick(m);
    }
    g_dot_orig(raid, hero, flag, global);
}

void CurioApplyDetour(uintptr_t self) {
    ++g_capture;
    g_curio_orig(self);
    --g_capture;
}

void TrapHitDetour(uintptr_t self) {
    ++g_capture;
    g_trap_hit_orig(self);
    --g_capture;
}

void TrapDisarmDetour(uintptr_t self) {
    ++g_capture;
    g_trap_disarm_orig(self);
    --g_capture;
}

// Hook a trap closure only where this build has it, byte for byte.
template <size_t N>
bool HookTrap(ptrdiff_t rva, const unsigned char (&prologue)[N], void* detour, CurioApplyFn* orig,
              const char* what) {
    void* fn = reinterpret_cast<void*>(g_base + rva);
    void* o = nullptr;
    if (IsBadReadPtr(fn, N) || memcmp(fn, prologue, N) != 0 ||
        MH_CreateHook(fn, detour, &o) != MH_OK || MH_EnableHook(fn) != MH_OK) {
        Logf("effect sync: %s is not where this build expects it -- its effects stay on the "
             "host's heroes (a reload repairs the guest)", what);
        return false;
    }
    *orig = reinterpret_cast<CurioApplyFn>(o);
    return true;
}

void ApplyOne(const EffectApplyMsg& m) {
    const uintptr_t raid = Raid();
    const uintptr_t target = HeroByGuid(m.target);
    uintptr_t source = HeroByGuid(m.source);
    if (!source) source = target;       // a trap or prop: the curio code uses the hero for both
    if (!raid || !target) {
        Logf("effect sync: cannot apply \"%s\" -- %s", m.name,
             !raid ? "no raid" : "no such hero here");
        return;
    }
    char name[sizeof(m.name)] = {};
    memcpy(name, m.name, sizeof(name) - 1);
    const auto find = reinterpret_cast<FindFn>(g_base + kFindEffect);
    uintptr_t effect = 0;
    __try {
        effect = find(0, name);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        effect = 0;
    }
    if (!effect) {
        Logf("effect sync: this game has no effect called \"%s\" -- not applied", name);
        return;
    }
    g_replaying = true;
    __try {
        g_queue_orig(raid, target, source, effect, m.seed, m.flag, m.p7, m.p8, m.p9);
        Logf("effect sync: queued \"%s\" for hero guid=%u to match the host", name, m.target);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("effect sync: queueing \"%s\" raised an exception", name);
    }
    g_replaying = false;
}

// A FIGHT THAT HAS JUST BEGUN HERE ROLLS ON ITS OWN DICE, and so does the processor from then on.
// The host rolled this effect before its fight, on the general dice: rolling it here must not use up
// the seed both fights began with (2026-12-31: the first round started on other dice). So the
// fight's dice go back to where they were.
class KeepFightDice {
public:
    KeepFightDice(uintptr_t raid, bool host_used_them) {
        bool fight = false;
        const uintptr_t stream = ProcessStream(raid, &fight);
        if (fight && !host_used_them && SafeCopy(stream + kStream_State, &was_, sizeof(was_))) at_ = stream + kStream_State;
    }
    ~KeepFightDice() {
        if (!at_) return;
        __try {
            *reinterpret_cast<volatile int32_t*>(at_) = was_;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    KeepFightDice(const KeepFightDice&) = delete;
    KeepFightDice& operator=(const KeepFightDice&) = delete;

private:
    uintptr_t at_ = 0;
    int32_t was_ = 0;
};

// Queue everything the host sent, put the processor's stream where the host's
// was, and process -- the same roll, so the same outcome.
void ApplyPendingNow(uintptr_t raid) {
    for (int i = 0; i < g_pending_count; ++i) ApplyOne(g_pending[i]);
    g_pending_count = 0;
    bool rs = false;
    const uintptr_t stream = ProcessStream(raid, &rs);
    if (g_process_ready && g_process.stream_state != 0) {
        __try {
            *reinterpret_cast<volatile int32_t*>(stream + kStream_State) = g_process.stream_state;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        if (rs != (g_process.used_raid_stream != 0)) {
            Logf("effect sync: the host rolled from its %s stream, this side uses its %s one "
                 "-- same state, so the same roll",
                 g_process.used_raid_stream ? "raid" : "Rules", rs ? "raid" : "Rules");
        }
    } else {
        Logf("effect sync: no roll from the host after 5 s -- applying with this side's own");
    }
    g_replaying = true;
    __try {
        g_process_orig(raid);
        Logf("effect sync: applied the host's effects with the host's roll");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("effect sync: applying the queued effects raised an exception");
    }
    g_replaying = false;
    g_process_ready = false;
}

void ApplyPending() {
    const uintptr_t raid = Raid();
    if (!raid) return;
    const KeepFightDice keep(raid, g_process_ready && g_process.used_raid_stream != 0);
    ApplyPendingNow(raid);
}

// The host's step ticked these heroes' DOTs: tick them here the same way, from
// the same roll, so each DOT's remaining duration matches the host's.
void ApplyDotTicksNow(uintptr_t raid) {
    int ticked = 0;
    for (int i = 0; i < g_dot_count; ++i) {
        const DotTickMsg& m = g_dots[i];
        const uintptr_t hero = HeroByGuid(m.hero);
        if (!hero) continue;
        g_replaying = true;
        __try {
            if (m.stream_state != 0) {
                *reinterpret_cast<volatile int32_t*>(ProcessStream(raid, nullptr) + kStream_State) =
                    m.stream_state;
            }
            g_dot_orig(raid, hero, m.flag, g_base + kDotTickGlobal);
            ++ticked;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            Logf("effect sync: ticking hero guid=%u's DOTs raised an exception", m.hero);
        }
        g_replaying = false;
    }
    // Once per host step is plenty for the log: say how many heroes, not each one.
    static int said = 0;
    if (said < 6) {
        ++said;
        Logf("effect sync: ticked %d hero(es)' DOTs for the host's step", ticked);
    }
    g_dot_count = 0;
}

void ApplyDotTicks() {
    const uintptr_t raid = Raid();
    if (!raid) return;
    const KeepFightDice keep(raid, false);      // a step's ticks: never a fight's dice on the host
    ApplyDotTicksNow(raid);
}

} // namespace

// [diag] test_effect=<effect name> (host, testing only): on the host's first step
// in a raid, do EXACTLY what CurioInteractionEffectResult::Apply does to the
// first hero -- draw a seed, QueueEffect(raid, hero, hero, effect, seed, 0, 1.0,
// 0, 0), process the queue -- inside the capture window, so the forwarding path
// runs as it would for a real curio.
void TestEffectOnce() {
    static int state = 0;           // 0 unread, 1 armed, 2 done/off
    static char want[64] = {};
    if (state == 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        DdcIniStr("diag", "test_effect", "", want, sizeof(want), ini);
        state = want[0] ? 1 : 2;
        if (state == 1) Logf("effect sync: TEST -- the host will give its first hero \"%s\" on its first step", want);
    }
    if (state != 1 || CurrentRole() != Role::Host || !NetPeerConnected() || BattleIsLive()) return;
    state = 2;
    const uintptr_t raid = Raid();
    uintptr_t b = 0, hero = 0;
    if (!raid || !SafeCopy(raid + kRaid_PartyBegin, &b, 8) || !b || !SafeCopy(b, &hero, 8) || !hero) {
        Logf("effect sync: TEST -- no party hero to use");
        return;
    }
    const auto find = reinterpret_cast<FindFn>(g_base + kFindEffect);
    const auto draw = reinterpret_cast<int32_t (*)(uintptr_t)>(g_base + kRngDraw);
    const auto process = reinterpret_cast<ProcessFn>(g_base + kProcessEffects);
    const auto queue = reinterpret_cast<QueueFn>(g_base + kQueueEffect);   // through our detour
    __try {
        const uintptr_t effect = find(0, want);
        if (!effect) { Logf("effect sync: TEST -- no effect called \"%s\"", want); return; }
        const int32_t seed = draw(g_base + kRngStream);
        ++g_capture;
        queue(raid, hero, hero, effect, seed, 0, 0x3F800000u, 0, 0);
        process(raid);
        --g_capture;
        Logf("effect sync: TEST -- gave hero guid=%u \"%s\" (seed %d)", ActorGuid(hero), want, seed);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("effect sync: TEST -- applying \"%s\" raised an exception", want);
    }
}

// [diag] test_effect_at_fight=1: not on the first step but in the frame a fight starts, just before it.
bool TestAtFight() {
    static int at = -1;
    if (at < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        at = static_cast<int>(DdcIniInt("diag", "test_effect_at_fight", 0, ini));
    }
    return at > 0;
}

void EffectSyncTestAtFight() {
    if (g_enabled && TestAtFight()) TestEffectOnce();
}

void EffectSyncStepBegin() {
    ++g_capture;
    if (g_enabled && !TestAtFight()) TestEffectOnce();
}
void EffectSyncStepEnd() { if (g_capture > 0) --g_capture; }

bool InstallEffectSync(const Resolver& res, int enabled) {
    g_enabled = enabled != 0;
    if (!g_enabled) return false;
    g_base = res.module_base();
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) return false;
    void* q = reinterpret_cast<void*>(g_base + kQueueEffect);
    void* c = reinterpret_cast<void*>(g_base + kCurioEffectApply);
    void* p = reinterpret_cast<void*>(g_base + kProcessEffects);
    void* d = reinterpret_cast<void*>(g_base + kDotTick);
    void* qo = nullptr;
    void* co = nullptr;
    void* po = nullptr;
    void* dd = nullptr;
    if (MH_CreateHook(q, reinterpret_cast<void*>(&QueueDetour), &qo) != MH_OK ||
        MH_CreateHook(c, reinterpret_cast<void*>(&CurioApplyDetour), &co) != MH_OK ||
        MH_CreateHook(p, reinterpret_cast<void*>(&ProcessDetour), &po) != MH_OK ||
        MH_CreateHook(d, reinterpret_cast<void*>(&DotTickDetour), &dd) != MH_OK ||
        MH_EnableHook(q) != MH_OK || MH_EnableHook(c) != MH_OK || MH_EnableHook(p) != MH_OK ||
        MH_EnableHook(d) != MH_OK) {
        Logf("effect sync: could not hook the effect queue -- curio and trap effects "
             "will not reach the guest");
        g_enabled = false;
        return false;
    }
    g_queue_orig = reinterpret_cast<QueueFn>(qo);
    g_curio_orig = reinterpret_cast<CurioApplyFn>(co);
    g_process_orig = reinterpret_cast<ProcessFn>(po);
    g_dot_orig = reinterpret_cast<DotTickFn>(dd);
    HookTrap(kTrapTriggered, kTrapTriggeredPrologue, reinterpret_cast<void*>(&TrapHitDetour),
             &g_trap_hit_orig, "the trap outcome");
    HookTrap(kTrapDisarmed, kTrapDisarmedPrologue, reinterpret_cast<void*>(&TrapDisarmDetour),
             &g_trap_disarm_orig, "the trap disarm reward");
    Logf("effect sync ON -- bleeds, blights, buffs and debuffs the host's heroes get from "
         "curios and traps are given to the guest's heroes too");
    return true;
}

void OnPeerDotTick(const DotTickMsg& m) {
    if (!g_enabled || CurrentRole() != Role::Guest) return;
    Ev e{};
    e.kind = EvKind::Dot;
    e.dot = m;
    PushEvent(e);
}

void OnPeerEffectProcess(const EffectProcessMsg& m) {
    if (!g_enabled || CurrentRole() != Role::Guest) return;
    Ev e{};
    e.kind = EvKind::Process;
    e.process = m;
    PushEvent(e);
}

void OnPeerEffectApply(const EffectApplyMsg& m) {
    if (!g_enabled || CurrentRole() != Role::Guest) return;
    Ev e{};
    e.kind = EvKind::Apply;
    e.apply = m;
    e.apply.name[sizeof(m.name) - 1] = '\0';
    PushEvent(e);
}

void PollEffectSync() {
    if (!g_enabled || g_event_count == 0) return;
    if (CurrentGameState() != 8 || BattleIsLive()) return;
    // One host step at a time: the effects and ticks up to its roll, processed
    // with that roll -- effects first, ticks after, as the host's step does them.
    // Effects whose roll has not come wait for it: it follows them on the same
    // connection, so it comes, or the connection is gone.
    for (;;) {
        int roll = -1;
        for (int i = 0; i < g_event_count; ++i) {
            if (g_events[i].kind == EvKind::Process) { roll = i; break; }
        }
        const int upto = (roll >= 0) ? roll : g_event_count;
        bool effects = false;
        for (int i = 0; i < upto; ++i) effects = effects || g_events[i].kind == EvKind::Apply;
        if (roll < 0 && effects) {
            if (!NetPeerConnected()) {
                g_event_count = 0;             // the host left: nothing to roll with
                return;
            }
            // Ticks in front of the waiting effects belong to earlier steps.
            int lead = 0;
            g_dot_count = 0;
            while (lead < g_event_count && g_events[lead].kind == EvKind::Dot &&
                   g_dot_count < kDotPending) {
                g_dots[g_dot_count++] = g_events[lead].dot;
                ++lead;
            }
            if (lead) {
                ApplyDotTicks();
                PopEvents(lead);
            }
            return;
        }
        g_pending_count = 0;
        g_dot_count = 0;
        for (int i = 0; i < upto; ++i) {
            if (g_events[i].kind == EvKind::Apply && g_pending_count < kPending) {
                g_pending[g_pending_count++] = g_events[i].apply;
            } else if (g_events[i].kind == EvKind::Dot && g_dot_count < kDotPending) {
                g_dots[g_dot_count++] = g_events[i].dot;
            }
        }
        if (roll >= 0) {
            g_process = g_events[roll].process;
            g_process_ready = true;
            ApplyPending();
        }
        if (g_dot_count > 0) ApplyDotTicks();
        PopEvents(roll >= 0 ? roll + 1 : upto);
        if (g_event_count == 0) return;
    }
}

} // namespace ddc
