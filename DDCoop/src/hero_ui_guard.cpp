// hero_ui_guard.cpp -- keep hero-only UI out of a monster's turn.

#include "hero_ui_guard.h"

#include <windows.h>
#include <cstring>

#include "../../third_party/minhook/include/MinHook.h"
#include "dd_offsets.h"
#include "hover_probe.h"
#include "log.h"
#include "monster_tooltip.h"
#include "resolve.h"

namespace ddc {
namespace {

// WHY THE GUARD MOVED UP A LEVEL.
//
// The first version hooked Panel_DungeonView::Show_Area, because that is where
// the first crash was. It worked -- the log says "skipped Show_Area during a
// monster turn" -- and the very next instruction crashed instead:
//
//     EXCEPTION ACCESS_VIOLATION -- read address FFFFFFFFFFFFFFFF
//     in Panel_DungeonView::UpdatePropHighlights +0xDDB
//     from RaidUI::Screen::RaidDisplay::PrePanelShowInternal +0x136
//
// Same caller as before. Show_Area was not the hero UI; it was the first
// function of it. The panel-show sequence runs a whole family of
// Panel_DungeonView methods and every one of them assumes it has been handed a
// hero, so suppressing them individually is a queue with no visible end.
//
// The disassembly shows they all hang off one virtual call:
//
//     14074cd43  CALL qword ptr [RAX + 0x10]    ; the Panel_DungeonView pre-show
//     14074cd46  ...                            ; +0x136, the crash's caller
//
// so the whole family is skipped by declining PrePanelShowInternal once. One
// hook, one bounded change, instead of chasing its callees one crash at a time.
//
// AND THEN IT TURNED OUT TO BE THE WRONG IDEA ANYWAY.
//
// PrePanelShowInternal is not a once-per-turn "show the panel" call, it runs
// every frame -- 2000 suppressions in one turn -- and the battle state machine
// waits on the presentation it drives. Declining it for the length of a turn
// blanked the screen and deadlocked that turn in bs_turn_select_targets. Both
// symptoms, one cause.
//
// It is also very probably unnecessary now. The hero UI only ever got confused
// because the first version claimed player control GLOBALLY; with the claim
// narrowed to a single call site (see player_monster.cpp) every UI query of
// slot 4 still gets "a monster", exactly as before, and there is nothing for
// the UI to be wrong about.
//
// So the hook stays -- it is cheap, it proves the address is still right, and
// it is the safety net player_monsters refuses to run without -- but whether it
// SUPPRESSES anything is now a setting, off by default. Turn it on only if a
// hero-UI crash actually reappears.
//
// Resolved by ADDRESS rather than a string anchor -- it references no unique
// literal -- with the prologue checked before hooking, so a binary that has
// moved refuses to install rather than hooking whatever now sits there.
// Taken from the file, not from a disassembly listing: Ghidra prints the first
// instruction as "PUSH RBP" but it is actually encoded 40 55, with a redundant
// REX prefix. The check refused to install on that one byte, which is exactly
// what it is for -- and player_monsters refuses to install without the guard,
// so the miss cost nothing.
constexpr unsigned char kPrologue[] = {
    0x40, 0x55,             // PUSH RBP  (REX-prefixed)
    0x53,                   // PUSH RBX
    0x56,                   // PUSH RSI
    0x57,                   // PUSH RDI
    0x41, 0x54,             // PUSH R12
    0x41, 0x55,             // PUSH R13
};

using PreShowFn = void (*)(uintptr_t self);

PreShowFn g_original = nullptr;
bool g_enabled = false;
bool g_suppress = false;
bool g_monster_turn = false;
unsigned long g_suppressed = 0;

void PreShowDetour(uintptr_t self) {
    // The one place the RaidDisplay's address is handed to us for free.
    NoteRaidDisplay(self);

    if (g_enabled && g_suppress && g_monster_turn) {
        ++g_suppressed;
        if (g_suppressed <= 3 || (g_suppressed % 500) == 0) {
            Logf("hero-ui guard: skipped the hero panel show during a monster turn "
                 "(%lu so far)", g_suppressed);
        }
        return;
    }
    if (g_original) g_original(self);

    // AFTER the engine has recomputed who is under the cursor.
    //
    // RaidDisplay::PrePanelShowInternal touches the hovered-actor field at
    // +0x1780 three times a frame -- found by scanning for instructions that
    // reference that offset, after three attempts at getting the timing right by
    // reasoning about it. Writing before this ran was always undone; writing
    // after it leaves our creature in place for the panels that draw later,
    // which is why the sheet was only ever visible while genuinely hovering.
    PinMonsterForThisFrame();
}

} // namespace

bool InstallHeroUiGuard(const Resolver& res, int enabled) {
    if (!enabled) return false;

    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) {
        Logf("hero-ui guard: MH_Initialize failed (%d)", static_cast<int>(init));
        return false;
    }

    const uintptr_t fn = res.module_base() + off::kRaidDisplay_PrePanelShowInternal;
    if (IsBadReadPtr(reinterpret_cast<void*>(fn), sizeof(kPrologue)) ||
        memcmp(reinterpret_cast<void*>(fn), kPrologue, sizeof(kPrologue)) != 0) {
        Logf("hero-ui guard: rva 0x%llX does not look like PrePanelShowInternal "
             "(prologue mismatch) -- NOT installed",
             static_cast<unsigned long long>(off::kRaidDisplay_PrePanelShowInternal));
        return false;
    }

    void* orig = nullptr;
    if (MH_CreateHook(reinterpret_cast<void*>(fn), reinterpret_cast<void*>(&PreShowDetour),
                      &orig) != MH_OK ||
        MH_EnableHook(reinterpret_cast<void*>(fn)) != MH_OK) {
        Logf("hero-ui guard: hook failed");
        return false;
    }
    g_original = reinterpret_cast<PreShowFn>(orig);
    g_enabled = true;
    g_suppress = (enabled > 1);
    Logf("hero-ui guard ON  RaidUI::Screen::RaidDisplay::PrePanelShowInternal "
         "rva=0x%llX (prologue verified) -- %s",
         static_cast<unsigned long long>(off::kRaidDisplay_PrePanelShowInternal),
         g_suppress ? "SUPPRESSING the hero panel show on our monster turns"
                    : "watching only, suppression off");
    return true;
}

void SetMonsterTurnActive(bool active) {
    if (g_monster_turn == active) return;
    g_monster_turn = active;
    Logf("hero-ui guard: monster turn %s", active
             ? (g_suppress ? "STARTED (hero UI suppressed)" : "STARTED")
             : "ended");
}

bool MonsterTurnActive() { return g_monster_turn; }
unsigned long HeroUiSuppressed() { return g_suppressed; }

} // namespace ddc
