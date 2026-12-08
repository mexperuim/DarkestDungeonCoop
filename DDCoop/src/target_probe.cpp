// target_probe.cpp -- the target selector, and the seam for controlling it.
//
// HOW THIS WAS FOUND, AFTER FIVE FAILED MEMORY SWEEPS
// The chosen target is not stored anywhere in Battle or the acting Actor, which
// is why sweeping for it kept coming up empty:
//
//   battle+0x230  the ACTING actor -- cycles in initiative order
//   battle+0x038  the monster party -- constant for the fight
//   battle+0x218  a vector, but the Swine Prince points at itself on its turn
//   brain debug   prints empty candidate arrays even when targeting works
//
// The decompiler answered it in one pass. The monster brain's target selector
// ends with:
//
//     *param_2   = begin;
//     param_2[1] = end;
//     param_2[2] = capacity;
//     return param_2;
//
// -- a std::vector header. Targets are PRODUCED and returned, never parked. So
// the seam is the same shape as the skill seam: hook the function, let the
// original run, and rewrite the result.
//
// Located by the string anchor " Valid Target indexes: ", which is referenced
// from this function only. (The string is printed only under
// -enabledebugmonsterbrainoutput, but the reference exists regardless.)
//
// Read-only for now: log the vector the engine produced and resolve its
// elements against the controller table, to confirm the element type is Actor*
// before anything writes.

#include "target_probe.h"

#include <windows.h>
#include <cstdio>

#include "../../third_party/minhook/include/MinHook.h"
#include "action.h"
#include "battle_probe.h"
#include "controller.h"
#include "log.h"
#include "net.h"
#include "resolve.h"

namespace ddc {
namespace {

constexpr const char* kAnchor = " Valid Target indexes: ";

// The real signature has twelve parameters; only the first two matter here --
// param_1 is the selector's context and param_2 is the out-vector it returns.
// Everything else is forwarded untouched by taking the trampoline's word for it.
using SelectFn = uintptr_t*(*)(uintptr_t*, uintptr_t*, uintptr_t*, uintptr_t*, float,
                               uintptr_t, uintptr_t*, uintptr_t, uintptr_t*,
                               unsigned, unsigned, char);

SelectFn g_original = nullptr;

// -1 observes. >= 0 rewrites the selector's chosen index on every call.
//
// CONFIRMED, and this experiment is what confirmed it: the index is a 0-BASED
// RANK IN THE TARGET PARTY. Twelve read-only samples stayed ambiguous between
// that and "index into the battle actor array", because every vector held a
// single element and both readings remained plausible. Forcing 0 settled it --
// every monster then attacked the front-rank hero, and the one turn where the
// engine had already chosen 0 behaved normally. No visible breakage.
//
// A rank is the ideal thing to put on the wire: it means the same on both
// machines with no translation, unlike a pointer or an array position (the
// actor array is initiative-ordered and re-rolled each round).
int g_force_target = -1;
const ControllerTable* g_table = nullptr;
unsigned long g_calls = 0;

template <typename T>
bool SafeRead(uintptr_t addr, T* out) {
    if (!addr || IsBadReadPtr(reinterpret_cast<void*>(addr), sizeof(T))) return false;
    __try {
        *out = *reinterpret_cast<volatile T*>(addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

uintptr_t* Detour(uintptr_t* p1, uintptr_t* p2, uintptr_t* p3, uintptr_t* p4, float p5,
                  uintptr_t p6, uintptr_t* p7, uintptr_t p8, uintptr_t* p9,
                  unsigned p10, unsigned p11, char p12) {
    uintptr_t* r = g_original
        ? g_original(p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12)
        : p2;
    ++g_calls;

    if (!r) return r;
    uintptr_t begin = 0, end = 0;
    if (!SafeRead(reinterpret_cast<uintptr_t>(r), &begin) ||
        !SafeRead(reinterpret_cast<uintptr_t>(r) + 8, &end)) {
        return r;
    }
    // Elements are 4 bytes, not 8: end-begin was consistently 4, and the
    // engine's own debug text calls them "Valid Target indexes". So this is a
    // std::vector<int> of target INDEXES, not of Actor pointers -- which is
    // both smaller and far better for the wire than a pointer would have been.
    const size_t n = (end > begin) ? (end - begin) / 4 : 0;

    // Two readings of the index, because the obvious one looks wrong:
    // resolving against the battle actor array made a monster target Wilbur
    // (another monster), and made index 1 mean Junia in one sample and Dismas
    // in another. "Valid Target indexes" much more likely means a position in
    // the target party, in RANK order -- which would also be ideal on the wire,
    // since a rank means the same thing on both machines with no translation.
    // Log both and let the data decide.
    char vals[320] = {};
    int w = 0;
    for (size_t k = 0; k < n && k < 8; ++k) {
        int idx = 0;
        if (!SafeRead(begin + k * 4, &idx)) break;

        const ActorSlot* by_array = g_table ? g_table->At(idx) : nullptr;

        // Rank reading, restricted to the side being targeted.
        //
        // The first attempt searched the whole table and kept returning the
        // Swine Prince, because he is size 2 with rankMask 0x7 -- bits 0,1,2 all
        // match, so he won every lookup. He is also on the wrong side: a monster
        // targets heroes. Restricting to heroes makes index 1 resolve to
        // Reynauld (rank 2), which is what sample 3 showed.
        const ActorSlot* by_rank = nullptr;
        if (g_table && idx >= 0 && idx < 8) {
            for (int a = 0; a < g_table->count(); ++a) {
                const ActorSlot& c = g_table->slots()[a];
                if (!c.is_hero) continue;                  // heroes are the targets
                if (c.rank_mask & (1u << idx)) { by_rank = &c; break; }
            }
        }
        w += snprintf(vals + w, sizeof(vals) - static_cast<size_t>(w),
                      "[%d array=%s rank=%s] ", idx,
                      by_array ? (by_array->name[0] ? by_array->name : "hero") : "?",
                      by_rank ? (by_rank->name[0] ? by_rank->name : "hero") : "?");
    }
    LogV("targets #%lu: count=%zu  %s", g_calls, n, n ? vals : "(empty)");

    // Rewrite in place: same buffer, same element count, only the value
    // changes. Nothing is reallocated and the vector header is untouched, so
    // the engine's own bookkeeping stays consistent.
    //
    // A target that arrived from the guest wins over the ini's test override,
    // which in turn wins over the engine's choice -- the same priority order
    // the skill seam uses, so a decision is never half remote and half local.
    int write_target = -1;
    bool from_remote = false;
    uint8_t remote_target = 0;
    // Player 2's own choice outranks everything: a monster this side commands is
    // never also being told what to do from the wire.
    bool player_ally = false;
    const int player_rank = TakePlayerTargetRank(&player_ally);
    // WHOSE TURN IS THIS? A target that arrived over the wire belongs to the
    // OTHER player's actor. A host hero's action arms its target rank on the guest
    // too, and nothing on the hero's own path consumes it -- so it sat armed until
    // the guest's next monster reached this selector, which then aimed at "rank 3"
    // with two heroes left. The guest died there twice (Swine Drummer, right after
    // Cosin aimed at rank 3), with no exception to catch. A remote target is only
    // for a remote actor; for our own it is discarded.
    const ActorSlot* acting = (g_table && g_table->count() > 0)
        ? g_table->Current(CurrentBattle()) : nullptr;
    const bool acting_is_remote = acting && acting->controller == Controller::Remote;
    const bool remote_is_friendly = ArmedRemoteIsFriendly();
    bool remote_ally = false;
    if (player_rank >= 0) {
        write_target = player_rank;
    } else if (acting_is_remote && ArmedRemoteTargetsOnly(acting->guid)) {
        // A skill the unit aims at ITSELF (the Plow Horse's Paw Ground, 12-07): the
        // engine's selector holds no rank to change, and writing the unit's own
        // rank there read off the end of the engine's array -- host and guest both
        // crashed. The engine targets the unit itself on every game anyway.
        TakeRemoteTarget(&remote_target);
        LogV("   TARGET from the other machine is the acting unit itself -- left to the game");
    } else if (TakeRemoteTarget(&remote_target)) {
        if (acting_is_remote) {
            write_target = remote_target;
            from_remote = true;
            remote_ally = remote_is_friendly;
        } else {
            LogV("   TARGET from the other machine ignored -- it was armed by the other "
                 "player's action, and this turn is not theirs");
        }
    } else if (g_force_target >= 0) {
        write_target = g_force_target;
    }

    // And never an index the target side does not have. The selector's indexes
    // are ranks in the party being targeted; one past the last living actor is a
    // read off the end of the engine's own array.
    if (write_target >= 0 && g_table) {
        int side = 0;
        // An ally pick (a guard, a heal: the panel's "its allies" row) is a rank on the
        // acting unit's OWN side; anything else is on the other side.
        // An ally pick -- the panel's "its allies" row, or another game's FRIENDLY
        // decision -- is a rank on the acting unit's OWN side.
        const bool own_side = (player_rank >= 0 && player_ally) || remote_ally;
        const bool targets_heroes = acting ? (own_side ? acting->is_hero : !acting->is_hero) : true;
        for (int a = 0; a < g_table->count(); ++a) {
            const ActorSlot& c = g_table->slots()[a];
            if (c.is_hero != targets_heroes) continue;
            for (int b = 0; b < 8; ++b) if (c.rank_mask & (1u << b)) side = side > b + 1 ? side : b + 1;
        }
        if (side > 0 && write_target >= side) {
            Logf("   TARGET OVERRIDE refused: rank %d does not exist on that side (%d rank(s)) "
                 "-- keeping the game's target", write_target + 1, side);
            write_target = -1;
        }
    }

    if (write_target >= 0 && n > 0) {
        int was = 0;
        SafeRead(begin, &was);
        __try {
            *reinterpret_cast<int*>(begin) = write_target;
            // Track provenance with a flag, not by comparing values: rank 0 is
            // a perfectly ordinary target, so the old value test reported two
            // genuine "0 -> 0" writes from the guest as if they were local.
            LogV("   TARGET OVERRIDE: %d -> %d%s", was, write_target,
                 from_remote ? "  (from the guest)" : "");
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            Logf("   target override failed (write faulted)");
        }
    }

    // The guest completes and sends the decision it staged at skill-select
    // time. Read the vector back rather than reusing write_target, so what
    // goes on the wire is what this machine will actually act on.
    //
    // An EMPTY vector still sends. Nine of fourteen monster turns in the first
    // live test returned nothing here -- self-buffs and other untargeted skills
    // -- and the earlier `if (n > 0)` guard silently dropped every one, so the
    // host waited for decisions that were never coming. "No target" is part of
    // the decision, not the absence of one.
    // Deliberately does NOT send. Only the single chosen rank is known here;
    // the full target list -- which an AoE needs -- exists only at execution, so
    // both sides send from there instead.
    return r;
}

} // namespace

bool InstallTargetProbe(const Resolver& res, const ControllerTable& table,
                        int force_target) {
    g_table = &table;
    g_force_target = force_target;

    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) {
        Logf("target probe: MH_Initialize failed (%d)", static_cast<int>(init));
        return false;
    }
    const uintptr_t fn = res.ResolveByStringAnchor(kAnchor);
    if (!fn) {
        Logf("target probe: could not resolve the target selector");
        return false;
    }
    void* orig = nullptr;
    if (MH_CreateHook(reinterpret_cast<void*>(fn), reinterpret_cast<void*>(&Detour), &orig) != MH_OK ||
        MH_EnableHook(reinterpret_cast<void*>(fn)) != MH_OK) {
        Logf("target probe: hook failed");
        return false;
    }
    g_original = reinterpret_cast<SelectFn>(orig);
    Logf("target probe ON  selector rva=0x%llX  (%s)",
         static_cast<unsigned long long>(fn - res.module_base()),
         g_force_target >= 0 ? "*** FORCING TARGETS ***" : "read-only");
    return true;
}

} // namespace ddc
