// rng_probe.cpp -- watch the named RNG streams, and force the guest onto the
// host's seed.
//
// WHY THIS IS NEEDED
// Two instances launched with the SAME -randomseed still produced different
// initiative orders. The logs say exactly why:
//
//     stream        host          guest
//     Rules         1234          1234      <- from -randomseed, matches
//     (unnamed)     1234          1234      <- matches
//     Battle        970148321     1586983023  <- DIVERGES
//
// -randomseed seeds the Rules stream; the Battle stream is reseeded from
// something else entirely, and that single uint32 is what makes the two battles
// roll differently. Only three reseeds happen in a whole battle, so the surface
// is tiny.
//
// MenaceCoop solved the same problem by forcing the guest to use the host's RNG.
// Darkest Dungeon makes that easy, because its reseed is a two-line function:
//
//     void RngStream::Reseed(RngStream* this, int seed) {
//         Log("PID: %d Name: %s Reseed seed %d", getpid(), this+0x10, seed);
//         this->state_0x08 = (seed != 0) ? seed : 0x17FA1;
//     }
//
// this+0x10 is the stream's name, this+0x08 its state. So substituting a seed
// for one named stream is a single assignment in the detour, and nothing else
// about the engine's behaviour changes.
//
// The host publishes its Battle seed; the guest applies it. Over the wire that
// is four bytes, once per battle.

#include "rng_probe.h"
#include "ini_gate.h"

#include <windows.h>
#include <cstdio>
#include <cstring>

#include "../../third_party/minhook/include/MinHook.h"
#include "log.h"
#include "net.h"
#include "resolve.h"

namespace ddc {
namespace {

constexpr const char* kAnchor = "PID: %d Name: %s Reseed seed %d\n";

// Field offsets, straight out of the decompiled Reseed.
constexpr ptrdiff_t kStream_State = 0x08;
constexpr ptrdiff_t kStream_Name = 0x10;

using ReseedFn = void(*)(uintptr_t stream, int seed);

ReseedFn g_original = nullptr;
int g_force_battle_seed = 0;    // 0 = observe only
int g_last_battle_seed = 0;
unsigned long g_reseeds = 0;

// The Battle stream itself, remembered so a late seed can still be applied.
//
// There is a genuine race: whichever instance reaches its battle first reseeds
// first, and the host cannot publish a seed it has not generated yet. Observed
// with half a second between them --
//     10:47:36.565  guest reseeds with its own value
//     10:47:37.130  host reseeds and publishes
//     10:47:37.133  guest receives it, already too late
// -- so the guest must be able to adopt the seed AFTER the fact by writing the
// stream state directly (offset 0x08, from the decompiled Reseed).
uintptr_t g_battle_stream = 0;

// The Rules stream is a global, not a heap object: the launch code writes its
// state inline at 0x142AC7508 right after logging "Reseed seed" with the name at
// 0x142AC7510, and the resolve check draws from 0x142AC7500 (FUN_14049D170).
// Resolved at install and trusted only if the name there reads "Rules".
constexpr uintptr_t kRulesStreamRva = 0x2ADD250;
uintptr_t g_rules_stream = 0;
uint32_t g_applied_seed = 0;

const char* StreamName(uintptr_t stream) {
    const char* p = reinterpret_cast<const char*>(stream + kStream_Name);
    if (IsBadReadPtr(p, 1)) return "?";
    return p;
}

void Detour(uintptr_t stream, int seed) {
    ++g_reseeds;
    const char* name = StreamName(stream);
    const bool is_battle = (strcmp(name, "Battle") == 0);

    if (is_battle) {
        g_last_battle_seed = seed;
        g_battle_stream = stream;

        // The host publishes; the guest adopts. A seed that arrived over the
        // wire beats the ini setting, so the manual step is only a fallback for
        // testing without a peer.
        if (CurrentRole() == Role::Host) {
            SendBattleSeed(static_cast<uint32_t>(seed));
        } else if (CurrentRole() == Role::Guest) {
            const uint32_t from_host = ReceivedBattleSeed();
            if (from_host != 0) {
                g_force_battle_seed = static_cast<int>(from_host);
                // The reseed just below leaves the host's value in the stream,
                // so the frame-tick fallback has nothing left to do. Marking it
                // applied HERE is what stops it: otherwise it fires a tick or
                // two later and writes the seed a second time, REWINDING the
                // stream and discarding whatever the battle has drawn since.
                // Seen live -- forced at 10:49:27.009, rewritten at .364.
                g_applied_seed = from_host;
            }
        }

        if (g_force_battle_seed != 0 && seed != g_force_battle_seed) {
            Logf("RNG: stream \"%s\" reseed %d -> FORCED %d (host's seed)",
                 name, seed, g_force_battle_seed);
            if (g_original) g_original(stream, g_force_battle_seed);
            return;
        }
    }

    Logf("RNG: stream \"%s\" reseed %d%s", name, seed,
         is_battle ? "   <-- this is the one that diverges between instances" : "");
    if (g_original) g_original(stream, seed);
}

// DEVELOPER TEST ONLY ([diag] draw_callers=1): every draw from the "Battle"
// stream during a fight is logged with the engine call sites that made it.
//
// Added 2026-10-04: a PvP fight parted because the guest drew ONE extra Battle
// uniform at the start of bs_after_turn (app.log diff); after it both machines
// drew the same sequence, one apart, and the next initiative roll differed.
// The engine's log says THAT a draw happened, never WHO made it; these call
// sites, lined up between the two machines, do.
using UniformFn = float(*)(uintptr_t stream);
UniformFn g_uniform_original = nullptr;
uintptr_t g_module_base_rng = 0;
bool g_draw_callers = false;

float UniformDetour(uintptr_t stream) {
    const float v = g_uniform_original ? g_uniform_original(stream) : 0.0f;
    if (!g_draw_callers || !stream) return v;
    const char* name = StreamName(stream);
    if (IsBadReadPtr(name, 7) || strcmp(name, "Battle") != 0) return v;
    void* frames[5] = {};
    const USHORT n = RtlCaptureStackBackTrace(1, 5, frames, nullptr);
    char where[160] = {};
    int w = 0;
    for (USHORT i = 0; i < n && w < 140; ++i) {
        const uintptr_t a = reinterpret_cast<uintptr_t>(frames[i]);
        if (a < g_module_base_rng || a - g_module_base_rng > 0x2000000) continue;   // not Darkest.exe
        w += sprintf_s(where + w, sizeof(where) - w, " 0x%llX",
                       static_cast<unsigned long long>(a - g_module_base_rng));
    }
    Logf("DRAW Battle %.10f  from%s", v, where);
    return v;
}

} // namespace

bool InstallRngProbe(const Resolver& res, int force_battle_seed) {
    g_force_battle_seed = force_battle_seed;

    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) {
        Logf("rng probe: MH_Initialize failed (%d)", static_cast<int>(init));
        return false;
    }
    // Three functions reference the format string; the Reseed method itself is
    // the first, and the only one that is a two-line setter.
    const uintptr_t fn = res.ResolveByStringAnchor(kAnchor);
    if (!fn) {
        Logf("rng probe: could not resolve RngStream::Reseed");
        return false;
    }
    void* orig = nullptr;
    if (MH_CreateHook(reinterpret_cast<void*>(fn), reinterpret_cast<void*>(&Detour), &orig) != MH_OK ||
        MH_EnableHook(reinterpret_cast<void*>(fn)) != MH_OK) {
        Logf("rng probe: hook failed");
        return false;
    }
    g_original = reinterpret_cast<ReseedFn>(orig);

    // [diag] draw_callers -- see UniformDetour. Only hooked when asked for.
    {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        g_draw_callers = DdcIniInt("diag", "draw_callers", 0, ini) != 0;
    }
    if (g_draw_callers) {
        g_module_base_rng = res.module_base();
        const uintptr_t uni = res.ResolveByStringAnchor(
            "PID: %d Name: %s Random uniform: %.10f Seed: %d\n");
        void* uorig = nullptr;
        if (uni && MH_CreateHook(reinterpret_cast<void*>(uni), reinterpret_cast<void*>(&UniformDetour),
                                 &uorig) == MH_OK &&
            MH_EnableHook(reinterpret_cast<void*>(uni)) == MH_OK) {
            g_uniform_original = reinterpret_cast<UniformFn>(uorig);
            Logf("rng probe: DEVELOPER TEST -- logging every Battle draw with its call sites "
                 "(RngStream::Uniform rva=0x%llX)",
                 static_cast<unsigned long long>(uni - res.module_base()));
        } else {
            Logf("rng probe: draw_callers asked for, but RngStream::Uniform could not be hooked");
        }
    }

    const uintptr_t rules = res.module_base() + kRulesStreamRva;
    const char* rname = StreamName(rules);
    if (!IsBadReadPtr(rname, 6) && strcmp(rname, "Rules") == 0) {
        g_rules_stream = rules;
        Logf("rng probe: Rules stream found (resolve checks follow the deciding side)");
    } else {
        Logf("rng probe: Rules stream NOT found at its address -- resolve checks roll "
             "independently on each machine");
    }
    Logf("rng probe ON  RngStream::Reseed rva=0x%llX  (%s)",
         static_cast<unsigned long long>(fn - res.module_base()),
         g_force_battle_seed ? "*** FORCING the Battle seed ***" : "observing");
    return true;
}

int LastBattleSeed() { return g_last_battle_seed; }

bool SetBattleStreamState(int state) {
    if (!g_battle_stream || state == 0) return false;
    __try {
        *reinterpret_cast<int*>(g_battle_stream + kStream_State) = state;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int RulesStreamState() {
    if (!g_rules_stream) return 0;
    int v = 0;
    __try {
        v = *reinterpret_cast<volatile int*>(g_rules_stream + kStream_State);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return v;
}

bool SetRulesStreamState(int state) {
    if (!g_rules_stream || state == 0) return false;
    __try {
        *reinterpret_cast<int*>(g_rules_stream + kStream_State) = state;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

int BattleStreamState() {
    if (!g_battle_stream) return 0;
    int v = 0;
    __try {
        v = *reinterpret_cast<volatile int*>(g_battle_stream + kStream_State);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return v;
}

void ApplyHostSeedIfPending() {
    if (CurrentRole() != Role::Guest) return;
    const uint32_t from_host = ReceivedBattleSeed();
    if (from_host == 0 || from_host == g_applied_seed) return;
    if (!g_battle_stream) return;              // no battle stream seen yet

    g_force_battle_seed = static_cast<int>(from_host);
    g_applied_seed = from_host;

    // Write the stream state directly, exactly as Reseed would have.
    __try {
        *reinterpret_cast<int*>(g_battle_stream + kStream_State) =
            static_cast<int>(from_host);
        Logf("RNG: adopted the host's Battle seed %u AFTER our own reseed "
             "(late by design -- see the race note above)", from_host);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("RNG: failed to write the Battle stream state");
    }
}

} // namespace ddc
