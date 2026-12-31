// guest_ui.cpp -- take the hero's character panel off the guest's screen.
//
// The guest commands monsters. The bottom-left panel is a hero sheet: portrait,
// class, the five hero skills, equipment, hero stats. None of it is theirs, none
// of it is actionable on their side, and it occupies exactly the space the
// monster panel should live in.
//
// WHAT THIS IS NOT. It is not an attempt to retarget that panel to monsters.
// Every entry point is typed on Hero* and HeroClass const* --
//
//     ShowHeroInfo(Hero*, HeroClass const*, bool)
//     ShowCombatSkillGrid(vec2, Hero*, HeroClass const*)
//     ShowEquipment(vec2, Hero*, HeroClass const*, bool)
//     ShowQuirks(vec2, Hero*)
//
// -- so handing any of them a monster is type confusion in the rendering path,
// where a fault takes the whole session. Monsters also have no portrait art and
// no skill icons on disk (only combat sprite sheets), so even a successful
// retarget would draw an empty frame and five blank buttons.
//
// WHY THESE TWO FUNCTIONS AND NOT THE PANEL PIPELINE. hero_ui_guard.cpp already
// tried suppressing higher up, at PrePanelShowInternal, and it blanked the
// screen and deadlocked the turn: that call runs every frame and the battle
// state machine waits on the presentation it drives. These are leaves by
// comparison -- ShowHeroInfo writes exactly four bytes of its own panel's state
// (+0x14C, +0x203, +0x204) and is otherwise pure drawing.
//
// ARITY IS THE SELECTION RULE. A detour may only forward arguments that arrive
// in registers; a stack argument would be read out of the detour's own frame.
//     ShowHeroInfo         this + Hero* + HeroClass* + bool   = 4, all registers
//     ShowCombatSkillGrid  this + vec2  + Hero* + HeroClass*  = 4, all registers
//     ShowEquipment        this + vec2  + Hero* + HeroClass* + bool = 5 -- LEFT
//                          ALONE, the fifth is on the stack
//
// REVERSIBLE BY ONE INI KEY, because a UI that cannot be turned back on is a
// worse bug than the one it fixes: [net] guest_hide_hero_ui=0.

#include "guest_ui.h"
#include "mem.h"
#include "dd_offsets.h"
#include "hamlet_mirror.h"
#include "ini_gate.h"
#include "seats.h"

#include <windows.h>
#include <cstring>

#include "../../third_party/minhook/include/MinHook.h"
#include "controller.h"
#include "log.h"
#include "join.h"
#include "hero_say.h"
#include "monster_tooltip.h"
#include "net.h"
#include "resolve.h"

namespace ddc {
using namespace off;   // dd_offsets.h
namespace {

// THE FIRST ATTEMPT HOOKED THE WRONG PANEL, and said so by staying silent:
// the hooks installed, the counter stayed at zero, and the guest's screen was
// unchanged. UI::Panel::CharacterDisplay is the TOWN roster sheet. The panel in
// a raid -- portrait, class, five skills, stats, trinkets -- is Panel_Hero, and
// the item grid beside it is Panel_Inventory. Both are their own classes, found
// by listing what Overlay_*/Panel_* types actually exist in the binary rather
// than by assuming the town panel was reused.
//
// Arity again decides what may be hooked:
//     Panel_Hero::ShowSelectedHero()            AEAAXXZ -> this only
//     Panel_Inventory::Show(RaidDisplay&)       UEAAX...  -> this + one
// Both fit in registers.
// Panel_Hero::Show -- the whole panel, portrait and skill strip included.
//
// ShowSelectedHero cleared the stat block but left the portrait, the class name
// and the five skill icons, because those are drawn by the panel's own Show.
// It is not in RTTI (it declares no lambdas), so it was found structurally:
// Panel_Inventory::Show is VIRTUAL and sits in vtable slot 2, both panels derive
// from the same base, and slot 2 of Panel_Hero's vtable is this. Same signature,
// so the same two-register forward is safe.

// EVERY panel's Show, so the next miss is a bisect rather than a guess.
//
// Panel_Hero::Show fired, was skipped, and the portrait/name/skill strip was
// STILL on screen -- so that strip belongs to some other panel. Each of these is
// virtual slot 2 of its own vtable, found the same structural way, and each is
// counted whether or not it is skipped. [diag] hide_panels is a bitmask:
//
//     1 Panel_Hero   2 Panel_Inventory   4 Panel_Banner
//     8 Panel_Map    16 Panel_DungeonView
//
// Default 7 (hero + inventory + the banner: the portrait and skill strip the
// guest has no use for -- 3 left it on screen in 0.7.2-dev). DungeonView draws the world and the creatures,
// so hiding it is a diagnostic, never something to ship.

using ShowHeroFn = void (*)(uintptr_t self);
using ShowInvFn  = void (*)(uintptr_t self, uintptr_t raid_display);

ShowHeroFn g_hero_info_original = nullptr;
ShowInvFn  g_skill_grid_original = nullptr;
ShowInvFn  g_hero_panel_original = nullptr;
ShowInvFn  g_banner_original = nullptr;
ShowInvFn  g_map_original = nullptr;
ShowInvFn  g_view_original = nullptr;
int g_mask = 7;
unsigned long g_n_banner = 0, g_n_map = 0, g_n_view = 0;
bool g_enabled = false;
bool g_hide = false;
unsigned long g_hidden = 0;
// PER HOOK, because "nothing changed on screen" could not distinguish "the hook
// never fires" from "the hook fires but this is not what draws that pixel". The
// first miss cost a build; counting each one separately makes the next miss
// self-diagnosing.
unsigned long g_n_selected = 0, g_n_panel = 0, g_n_inv = 0;

void NoteFirst(unsigned long* counter, const char* what) {
    if (++(*counter) != 1) return;
    Logf("guest UI: %s fired and was skipped", what);
}

// Only the player commanding the monsters (the hero panels are no use to them),
// and only once it is actually following a host. A guest that
// has not connected is still just someone playing Darkest Dungeon, and their own
// hero panel should be there.
bool ShouldHide() {
    return g_hide && IControlMonsters() && NetPeerConnected();
}

void HeroInfoDetour(uintptr_t self) {
    if (ShouldHide() && (g_mask & 1)) {
        ++g_hidden;
        NoteFirst(&g_n_selected, "Panel_Hero::ShowSelectedHero");
        return;
    }
    // Forwarded, but with the actor lookup answering "the monster you command".
    // The engine then builds its own hero strip around that creature.
    // Panel_Hero::ShowSelectedHero resolves its creature with the index it keeps
    // at +0xC8; pass that on so the substitution can recognise its own call.
    int selected = -1;
    __try {
        selected = *reinterpret_cast<const int*>(self + kHeroPanel_Tab);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        selected = -1;
    }
    SetHeroPanelIndex(selected);
    SetInHeroPanel(true);
    if (g_hero_info_original) g_hero_info_original(self);
    SetInHeroPanel(false);
}

void SkillGridDetour(uintptr_t self, uintptr_t raid_display) {
    if (ShouldHide() && (g_mask & 2)) {
        ++g_hidden;
        NoteFirst(&g_n_inv, "Panel_Inventory::Show");
        return;
    }
    if (g_skill_grid_original) g_skill_grid_original(self, raid_display);
}

void HeroPanelDetour(uintptr_t self, uintptr_t raid_display) {
    if (ShouldHide() && (g_mask & 1)) {
        ++g_hidden;
        NoteFirst(&g_n_panel, "Panel_Hero::Show");
        return;
    }
    if (g_hero_panel_original) g_hero_panel_original(self, raid_display);
}

// One shape for the three diagnostic panels: count always, skip only if its bit
// is set, and say once that it drew at all -- "which panels are even active in a
// dungeon" was the question the first three hooks could not answer.
void BannerDetour(uintptr_t self, uintptr_t rd) {
    if (++g_n_banner == 1) Logf("guest UI: Panel_Banner::Show draws here");
    if (ShouldHide() && (g_mask & 4)) {
        // CHICKEN AND EGG: the monster panel's address can only be learned by
        // watching the engine draw it, and hiding the banner stops it being
        // drawn. Suppressing from the first frame meant the panel was never
        // found, our replacement had nothing to draw, and the space stayed empty
        // -- which looked exactly like "no change".
        //
        // So the banner draws until the panel has been captured, then we take
        // over. The cost is the hero strip appearing for the first frames of the
        // first fight; the alternative is it never working at all.
        if (!MonsterPanelKnown()) {
            if (g_banner_original) g_banner_original(self, rd);
            return;
        }
        ++g_hidden;
        // The banner carries BOTH the hero strip and the monster sheet, as
        // children dispatched virtually -- so declining it drops both. Put the
        // one the guest actually wants back, by drawing that child directly.
        DrawPinnedMonsterPanel();
        return;
    }
    // THE STRIP IS THE BANNER'S, not Panel_Hero's.
    //
    // Skipping Panel_Hero::ShowSelectedHero removed the stat block and left the
    // portrait and the five skill icons; only hiding Panel_Banner removed those.
    // So the substitution window belonged here all along -- scoping it to
    // Panel_Hero meant it was open while something else drew.
    SetInHeroPanel(true);
    if (g_banner_original) g_banner_original(self, rd);
    SetInHeroPanel(false);
}

void MapDetour(uintptr_t self, uintptr_t rd) {
    if (++g_n_map == 1) Logf("guest UI: Panel_Map::Show draws here");
    if (ShouldHide() && (g_mask & 8)) { ++g_hidden; return; }
    if (g_map_original) g_map_original(self, rd);
}

void ViewDetour(uintptr_t self, uintptr_t rd) {
    if (++g_n_view == 1) Logf("guest UI: Panel_DungeonView::Show draws here");
    // The dungeon view draws every frame and early: the right moment to say
    // which creature the monster panel should be showing.
    PinMonsterForThisFrame();
    if (ShouldHide() && (g_mask & 16)) { ++g_hidden; return; }
    if (g_view_original) g_view_original(self, rd);
}

// THE GUEST DOES NOT LOOT. Its inventory already follows the host's (item_sync.cpp adds what it
// lacks and removes its surplus), so a loot screen on the guest would only let it take things the
// host is also taking.
//
// The screen's own buttons cannot be pressed for it. Close first counts the loot's QUEST items and,
// if there are any, opens a confirm popup the held guest cannot click. Take All does not close a
// screen whose items do not fit, and a full inventory is normal mid-dungeon.
//
// So the guest closes the screen with the routine both buttons end in, called right after the
// engine's own frame of the screen -- where OverlayLoot::ShowScreen itself calls it -- and only
// while the screen is OPEN. The screen's state is its first int: 0 idle, 1 opening, 2 open (buttons
// live), 3 closing, 4 the next batch of loot is due. Nothing is taken.
constexpr int       kLootStateOpen  = 2;
ShowInvFn g_loot_original = nullptr;
uintptr_t g_loot_close = 0;

void LootDetour(uintptr_t self, uintptr_t rd) {
    if (g_loot_original) g_loot_original(self, rd);
    if (CurrentRole() != Role::Guest || !NetPeerConnected() || !self || !g_loot_close) return;
    __try {
        if (*reinterpret_cast<volatile int*>(self) != kLootStateOpen) return;
        reinterpret_cast<void (*)(uintptr_t)>(g_loot_close)(self);
        Logf("guest UI: loot screen closed -- the guest's inventory follows the host's");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("guest UI: closing the loot screen faulted");
    }
}

// DEVELOPER TEST ONLY ([diag] test_take_loot=1, the host): a test fight can be
// played past its loot screen without a click. Presses Take All (+0x218, what
// the button's lambda sets) once per screen; a screen still open after the
// engine has consumed that press (a full inventory) gets Close (+0x219).
ShowInvFn g_host_loot_original = nullptr;

void HostLootDetour(uintptr_t self, uintptr_t rd) {
    if (g_host_loot_original) g_host_loot_original(self, rd);
    static uintptr_t took = 0;
    __try {
        const int state = *reinterpret_cast<volatile int*>(self);
        if (state != kLootStateOpen) {
            if (state == 0) took = 0;
            TestDismissDialogs(false);
            return;
        }
        TestDismissDialogs(true);
        volatile uint8_t* take = reinterpret_cast<volatile uint8_t*>(self + kLootScreen_Take);
        volatile uint8_t* close = reinterpret_cast<volatile uint8_t*>(self + kLootScreen_Close);
        if (took != self) {
            took = self;
            *take = 1;
            Logf("loot: DEVELOPER TEST -- the host takes all");
        } else if (*take == 0 && *close == 0) {
            *close = 1;
            Logf("loot: DEVELOPER TEST -- the loot did not all fit; closing the screen");
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// THE QUEST COMPLETE CHOICE ("return to the Hamlet" / "continue the raid") is
// the other end-of-fight screen a held guest could not get past -- the panel
// told it to press F10, which no player knows to do. RaidUI::Panel::QuestInfo::
// DrawQuestCompletePresentation (0x74E880, this = QuestInfo; RTTI lambdas,
// decomp addr_140742410.txt) draws two buttons whose handlers both set
// QuestInfo+0x148 = 3 ("chosen") and +0x14C to the choice:
//     <lambda_1> 0x7506C0  1 = return to the Hamlet ("str_return_to_hamlet_tooltip")
//     <lambda_2> 0x7504E0  2 = continue the raid    ("str_continue_raid_tooltip")
// The buttons are live while +0x148 is 1 or 2 and the presentation is fully in
// (+0x150 == 1, or its alpha +0x15C at 1.0). "Continue" exists only if the
// quest allows it: a plot quest's definition says so at +0x584 (the list at
// DAT_14117d930+0x48, 0x780 apart, matched on id +0x40 against the raid's
// quest, Raid+0x52C0 -> +0x40, when that quest's +0x104 says it is a plot one).
//
// The HOST decides where the party goes. Where "continue" is offered the guest
// takes it: if the host continues, both are in the dungeon; if the host goes
// home, the Hamlet resync brings the guest along from a settled dungeon state
// (resync.cpp), which "continue" leaves it in. Where it is not offered, the
// guest waits on the screen for that same resync. The handler is called as the
// button calls it -- it reads only its functor's QuestInfo (+8).
using QuestPresentationFn = void (*)(uintptr_t quest_info);
QuestPresentationFn g_quest_original = nullptr;
uintptr_t g_base_ui = 0;

bool QuestAllowsContinuing() {
    uintptr_t raid = 0, quest = 0;
    if (!SafeCopy(g_base_ui + kGlobal_RaidForQuest, &raid, 8) || !raid ||
        !SafeCopy(raid + kRaid_Quest, &quest, 8) || !quest) return true;
    uint8_t plot = 0;
    if (!SafeCopy(quest + kQuest_IsPlot, &plot, 1) || !plot) return true;
    int32_t id = 0;
    uintptr_t db = 0, b = 0, e = 0;
    if (!SafeCopy(quest + kQuest_PlotId, &id, 4) || !SafeCopy(g_base_ui + kGlobal_PlotQuests, &db, 8) || !db ||
        !SafeCopy(db + kPlotDb_Begin, &b, 8) || !SafeCopy(db + kPlotDb_End, &e, 8)) return true;
    uintptr_t found = 0;
    for (uintptr_t q = b; q && q < e; q += 0x780) {
        int32_t qid = 0;
        if (SafeCopy(q + kPlotQuest_Id, &qid, 4) && qid == id) found = q;
    }
    uint8_t can = 1;
    if (found) SafeCopy(found + kPlotQuest_CanRetreat, &can, 1);
    return can != 0;
}

void QuestPresentationDetour(uintptr_t qi) {
    if (g_quest_original) g_quest_original(qi);
    if (CurrentRole() != Role::Guest || !NetPeerConnected() || !qi) return;
    static uintptr_t waiting_said = 0;
    __try {
        const int state = *reinterpret_cast<volatile int*>(qi + kQuestInfo_State);
        if (state != 1 && state != 2) { waiting_said = 0; return; }
        const int fade = *reinterpret_cast<volatile int*>(qi + kQuestInfo_Fade);
        const float alpha = *reinterpret_cast<volatile float*>(qi + kQuestInfo_Alpha);
        if (fade != 1 && alpha != 1.0f) return;
        if (!QuestAllowsContinuing()) {
            if (waiting_said != qi) {
                waiting_said = qi;
                Logf("guest UI: quest complete -- this quest ends here; waiting for the host "
                     "to take the party home");
            }
            return;
        }
        struct { void* vtable; uintptr_t quest_info; } functor{nullptr, qi};
        reinterpret_cast<void (*)(void*)>(g_base_ui + kQuestContinue)(&functor);
        Logf("guest UI: quest complete -- continuing here; the host decides whether the "
             "party goes home, and this game follows it");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("guest UI: the quest-complete screen faulted");
    }
}

// ONLY THE HOST TAKES THE PARTY HOME. A guest whose input is its own (F10) can reach the two
// buttons that end the expedition: the quest panel's leave question answered yes, and "return
// to the Hamlet" on the quest-complete screen. Pressed first by a guest, its game went home
// alone and neither side noticed. So on a guest that follows the host they work only once the
// host's own report says it is no longer in the dungeon.
using ButtonFn = uintptr_t (*)(uintptr_t functor, uintptr_t b);
ButtonFn g_leave_original = nullptr;
ButtonFn g_return_original = nullptr;

bool HostStillInDungeon() {
    if (CurrentRole() != Role::Guest || !NetPeerConnected() || !JoinFollowing()) return false;
    GameStateMsg host{};
    if (!PeerGameState(&host)) return true;                       // not reported yet
    return (host.state >= 5 && host.state <= 8) || host.state == 25;   // 25: its loading screen
}

uintptr_t LeaveDetour(uintptr_t functor, uintptr_t b) {
    if (HostStillInDungeon()) {
        Logf("guest UI: leaving the dungeon is the host's decision -- not done here, the host is "
             "still in it");
        SayWhyIgnored(kIgnoredLeaving);
        return 0;
    }
    return g_leave_original(functor, b);
}

uintptr_t ReturnDetour(uintptr_t functor, uintptr_t b) {
    if (HostStillInDungeon()) {
        Logf("guest UI: going home is the host's decision -- not done here, the host is still in "
             "the dungeon");
        SayWhyIgnored(kIgnoredLeaving);
        return 0;
    }
    return g_return_original(functor, b);
}

bool HookOne(uintptr_t fn, void* detour, void** original, const char* what) {
    if (MH_CreateHook(reinterpret_cast<void*>(fn), detour, original) != MH_OK ||
        MH_EnableHook(reinterpret_cast<void*>(fn)) != MH_OK) {
        Logf("guest UI: could not hook %s at %p", what, reinterpret_cast<void*>(fn));
        return false;
    }
    return true;
}

} // namespace

bool InstallGuestUi(const Resolver& res, int hide_hero_ui, int panel_mask) {
    g_hide = hide_hero_ui != 0;
    g_mask = panel_mask;

    // NOT ON THE HOST, AT ALL. Every one of these detours declines to do
    // anything unless this side is the guest, so installing them on the host
    // patched five renderer functions to no purpose. A hook that can never
    // change behaviour is still a patched function, and the host is the machine
    // running the real campaign. The host reported mods missing today for
    // reasons not yet established; whether or not these hooks are responsible,
    // there is no argument for leaving them in a process that cannot use them.
    if (CurrentRole() == Role::Host) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        void* lo = nullptr;
        if (DdcIniInt("diag", "test_take_loot", 0, ini) &&
            MH_Initialize() != MH_ERROR_MEMORY_ALLOC &&
            HookOne(res.module_base() + kLootShowScreen, reinterpret_cast<void*>(&HostLootDetour),
                    &lo, "OverlayLoot::ShowScreen")) {
            g_host_loot_original = reinterpret_cast<ShowInvFn>(lo);
            Logf("loot: DEVELOPER TEST -- the host takes its loot by itself");
        }
    }
    if (CurrentRole() != Role::Guest) {
        Logf("guest UI: not installed -- this side is the %s, and these hooks only "
             "ever act on the guest",
             RoleName(CurrentRole()));
        return false;
    }
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) {
        Logf("guest UI: MH_Initialize failed (%d)", static_cast<int>(init));
        return false;
    }
    const uintptr_t base = res.module_base();
    g_loot_close = base + kLootClose;
    g_base_ui = base;

    void* o = nullptr;
    if (HookOne(base + kShowSelectedHero, reinterpret_cast<void*>(&HeroInfoDetour), &o,
                "Panel_Hero::ShowSelectedHero")) {
        g_hero_info_original = reinterpret_cast<ShowHeroFn>(o);
        g_enabled = true;
    }
    o = nullptr;
    if (HookOne(base + kInventoryShow, reinterpret_cast<void*>(&SkillGridDetour), &o,
                "Panel_Inventory::Show")) {
        g_skill_grid_original = reinterpret_cast<ShowInvFn>(o);
        g_enabled = true;
    }

    o = nullptr;
    if (HookOne(base + kHeroPanelShow, reinterpret_cast<void*>(&HeroPanelDetour), &o,
                "Panel_Hero::Show")) {
        g_hero_panel_original = reinterpret_cast<ShowInvFn>(o);
        g_enabled = true;
    }

    o = nullptr;
    if (HookOne(base + kBannerShow, reinterpret_cast<void*>(&BannerDetour), &o,
                "Panel_Banner::Show")) {
        g_banner_original = reinterpret_cast<ShowInvFn>(o);
    }
    o = nullptr;
    if (HookOne(base + kMapShow, reinterpret_cast<void*>(&MapDetour), &o,
                "Panel_Map::Show")) {
        g_map_original = reinterpret_cast<ShowInvFn>(o);
    }
    o = nullptr;
    if (HookOne(base + kDungeonViewShow, reinterpret_cast<void*>(&ViewDetour), &o,
                "Panel_DungeonView::Show")) {
        g_view_original = reinterpret_cast<ShowInvFn>(o);
    }

    o = nullptr;
    if (g_hide && HookOne(base + kLootShowScreen, reinterpret_cast<void*>(&LootDetour), &o,
                          "OverlayLoot::ShowScreen")) {
        g_loot_original = reinterpret_cast<ShowInvFn>(o);
    }
    o = nullptr;
    if (HookOne(base + kQuestPresentation, reinterpret_cast<void*>(&QuestPresentationDetour),
                &o, "QuestInfo::DrawQuestCompletePresentation")) {
        g_quest_original = reinterpret_cast<QuestPresentationFn>(o);
    }

    o = nullptr;
    if (HookOne(base + off::kFnLeaveDungeon, reinterpret_cast<void*>(&LeaveDetour), &o,
                "the leave-the-dungeon button")) {
        g_leave_original = reinterpret_cast<ButtonFn>(o);
    }
    o = nullptr;
    if (HookOne(base + off::kQuestReturnHome, reinterpret_cast<void*>(&ReturnDetour), &o,
                "the return-to-the-Hamlet button")) {
        g_return_original = reinterpret_cast<ButtonFn>(o);
    }

    if (g_enabled) {
        Logf("guest UI: hide mask %d (1 hero, 2 inventory, 4 banner, 8 map, "
             "16 dungeon view)", g_mask);
        Logf("guest UI %s -- the raid hero panel (Panel_Hero) and the party "
             "inventory (Panel_Inventory) are %s on the guest (host unaffected). "
             "If the counter stays at 0 while connected, these are the wrong "
             "functions and nothing has actually been hidden",
             g_hide ? "ON " : "installed but PASSIVE",
             g_hide ? "hidden" : "left alone");
    }
    return g_enabled;
}

unsigned long GuestUiHidden() { return g_hidden; }

} // namespace ddc
