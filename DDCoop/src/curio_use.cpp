// curio_use.cpp -- the host uses a curio for a chosen hero, without the curio window.
//
// The engine does this itself: an afflicted hero, or one with a compulsion, grabs a curio
// before the player is asked. RaidDisplay::HandleCurioAfflictionAndQuirkInteraction
// (0x772680, called by HandleStepOnNewTile on the curio's tile) then
//   1. makes that hero the current one   Raid+0x438, and the hero panel's page
//   2. names it as the event's hero      RaidDisplay+0x2E30 (= event+0xD78)
//   3. opens the event "by hand"         0x712B70(event, prop, 0, 1, text)
// With "by hand" set (event+0x778) ShowCurio (0x7107C0) goes straight to InvestigateCurio
// and draws no window. UseCurioByHand is those three steps for any living party hero.
#include "curio_use.h"

#include <windows.h>
#include <cstdint>
#include <cstring>

#include "MinHook.h"
#include "controller.h"
#include "dd_offsets.h"
#include "ini_gate.h"
#include "log.h"
#include "net.h"
#include "resolve.h"

namespace ddc {
namespace {

constexpr ptrdiff_t kCompulsion        = 0x772680;  // bool(RaidDisplay*, Prop*): did a hero grab it?
constexpr ptrdiff_t kOpenCurio         = 0x712B70;  // void(event, Prop*, 0, by_hand, text)
constexpr ptrdiff_t kHeroDeselectSkill = 0x5CDF70;  // void(Hero*, -1, 1), as step 1 calls it
constexpr ptrdiff_t kDisplay_Event     = 0x20B8;
constexpr ptrdiff_t kDisplay_EventHero = 0x2E30;
constexpr ptrdiff_t kDisplay_HeroPage  = 0x3F88;    // int; +4: how many pages
constexpr ptrdiff_t kDisplay_State     = 0x40B0;    // int; 3 = an event is up; its clock at 0x4110
constexpr ptrdiff_t kDisplay_StateTime = 0x4110;
constexpr ptrdiff_t kRaid_PartyBegin   = 0x08;
constexpr ptrdiff_t kRaid_PartyEnd     = 0x10;
constexpr ptrdiff_t kRaid_CurrentHero  = 0x438;
constexpr ptrdiff_t kRaid_Battle       = 0x4B20;
constexpr ptrdiff_t kHero_ChosenSkill  = 0x141C;
constexpr unsigned char kCompulsionPrologue[] = {0x48, 0x89, 0x5C, 0x24, 0x18, 0x55, 0x56, 0x57,
                                                 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57};
constexpr unsigned char kOpenPrologue[] = {0x40, 0x53, 0x55, 0x56, 0x57, 0x48, 0x81, 0xEC,
                                           0x68, 0x01, 0x00, 0x00};

uintptr_t g_base = 0;
using CompulsionFn = bool (*)(uintptr_t display, uintptr_t prop);
using OpenFn = void (*)(uintptr_t event, uintptr_t prop, int, char by_hand, const char* text);
using DeselectFn = void (*)(uintptr_t hero, int, char);
CompulsionFn g_compulsion_orig = nullptr;

template <typename T> T& At(uintptr_t p, ptrdiff_t off) { return *reinterpret_cast<T*>(p + off); }

bool UseCurioByHand(uintptr_t display, uintptr_t prop, int party_index) {
    __try {
        const uintptr_t raid = At<uintptr_t>(g_base, off::kGlobal_Raid);
        const uintptr_t* b = At<uintptr_t*>(raid, kRaid_PartyBegin);
        const uintptr_t* e = At<uintptr_t*>(raid, kRaid_PartyEnd);
        const int n = static_cast<int>(e - b);
        if (party_index < 0 || party_index >= n || !b[party_index]) return false;
        const uintptr_t hero = b[party_index];
        if (At<int>(display, kDisplay_State) != 3) {
            At<int>(display, kDisplay_State) = 3;
            At<uint64_t>(display, kDisplay_StateTime) = 0;
        }
        if (hero != At<uintptr_t>(raid, kRaid_CurrentHero)) {
            At<int>(hero, kHero_ChosenSkill) = -1;
            if (!At<int>(raid, kRaid_Battle)) {
                reinterpret_cast<DeselectFn>(g_base + kHeroDeselectSkill)(hero, -1, 1);
            }
        }
        At<uintptr_t>(raid, kRaid_CurrentHero) = hero;
        int page = n - party_index - 1;
        const int pages = At<int>(display, kDisplay_HeroPage + 4);
        if (page > pages) page = pages - 1;
        At<int>(display, kDisplay_HeroPage) = page < 0 ? 0 : page;
        At<uintptr_t>(display, kDisplay_EventHero) = hero;
        reinterpret_cast<OpenFn>(g_base + kOpenCurio)(display + kDisplay_Event, prop, 0, 1, nullptr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("curio: opening it raised an exception");
        return false;
    }
}

bool CompulsionDetour(uintptr_t display, uintptr_t prop) {
    const bool grabbed = g_compulsion_orig(display, prop);
    if (CurrentRole() != Role::Host || !prop) return grabbed;
    // [diag] test_curio_hero=N (1-4, party order): the host's party steps on a curio and
    // hero N uses it by hand.
    static int want = -1;
    if (want < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        want = static_cast<int>(DdcIniInt("diag", "test_curio_hero", 0, ini));
    }
    if (want < 1) return grabbed;
    const uintptr_t raid = At<uintptr_t>(g_base, off::kGlobal_Raid);
    char now[48] = {}, then[48] = {};
    ActorName(At<uintptr_t>(raid, kRaid_CurrentHero), now, sizeof(now));
    Logf("curio: TEST -- stepped on a curio; %s is selected, a compulsion %s", now,
         grabbed ? "grabbed it (left alone)" : "did not");
    if (grabbed) return true;
    if (!UseCurioByHand(display, prop, want - 1)) return false;
    ActorName(At<uintptr_t>(raid, kRaid_CurrentHero), then, sizeof(then));
    Logf("curio: TEST -- %s uses it by hand (party place %d)", then, want);
    return true;
}

} // namespace

bool InstallCurioUse(const Resolver& res) {
    g_base = res.module_base();
    void* at = reinterpret_cast<void*>(g_base + kCompulsion);
    if (memcmp(at, kCompulsionPrologue, sizeof(kCompulsionPrologue)) != 0 ||
        memcmp(reinterpret_cast<void*>(g_base + kOpenCurio), kOpenPrologue, sizeof(kOpenPrologue)) != 0) {
        Logf("curio: the game's curio code is not where this build expects it -- off");
        return false;
    }
    void* orig = nullptr;
    if (MH_CreateHook(at, reinterpret_cast<void*>(&CompulsionDetour), &orig) != MH_OK ||
        MH_EnableHook(at) != MH_OK) {
        Logf("curio: could not hook the curio step");
        return false;
    }
    g_compulsion_orig = reinterpret_cast<CompulsionFn>(orig);
    return true;
}

} // namespace ddc
