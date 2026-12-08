// hover_probe.cpp -- locate the engine's "unit under the cursor".

#include "hover_probe.h"

#include <windows.h>
#include <cstring>

#include "controller.h"
#include "dd_offsets.h"
#include "log.h"

namespace ddc {
namespace {

uintptr_t g_display = 0;

// The answer, cached each frame. It is
// one pointer read and a table lookup, and targeting depends on it.
uintptr_t g_hovered = 0;
unsigned g_hovered_guid = 0;
int g_hovered_rank = -1;
bool g_hovered_is_hero = false;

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

// rank_mask is a bit per rank (0x1 = rank 1). Return a 0-based index.
int RankFromMask(unsigned mask) {
    for (int i = 0; i < 4; ++i) {
        if (mask & (1u << i)) return i;
    }
    return -1;
}

} // namespace

// The memory scan that found kRaidDisplay_HoveredActor was retired 2026-12-06 (its
// answer is in dd_offsets.h); the hovered-unit lookup above is all that is left.
void InstallHoverProbe(int) {}

void NoteRaidDisplay(uintptr_t self) {
    // The hovered actor is read from this object for targeting.
    if (!self || g_display == self) return;
    g_display = self;
}

void HoverProbeTick(const ControllerTable& table) {
    if (!g_display || table.count() <= 0) return;

    uintptr_t who = 0;
    SafeRead(g_display + off::kRaidDisplay_HoveredActor, &who);
    if (who != g_hovered) {
        g_hovered = who;
        const ActorSlot* s = who ? table.ByActor(who) : nullptr;
        g_hovered_guid = s ? s->guid : 0;
        g_hovered_rank = s ? RankFromMask(s->rank_mask) : -1;
        g_hovered_is_hero = s && s->is_hero;
    }

}

int HoveredRank() { return g_hovered_rank; }
uintptr_t RaidDisplayPtr() { return g_display; }

unsigned HoveredGuid() { return g_hovered_guid; }
bool HoveredIsHero() { return g_hovered_is_hero; }

} // namespace ddc
