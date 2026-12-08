// monster_tooltip.cpp -- borrow the game's own enemy inspect panel.
//
// Hovering an enemy draws a complete monster character sheet: display name,
// HP 21/21, the creature's types, PROT/DODGE/SPD, five resistances, and its
// skills BY LOCALIZED NAME with icons. Every hard part of drawing a monster
// panel -- no portrait art, no skill icons, unknown stat indices, matching the
// font -- the engine has already solved, for an Actor, which a monster is.
//
// So the plan stops being "reproduce the look" and becomes "ask the engine to
// draw it where we want it".
//
// THE TRAIL, each step confirmed by cross-reference rather than by name:
//
//   ResistanceDisplay::SingleResistance(Actor const*, eResistanceType, vec2)
//                                                            0x817950
//     <- called 8x by FUN_14080B760, the resistance block
//        <- FUN_14069C2F0  "character_title_stats_and_resistances"  town
//        <- FUN_1407ED790  "character_title_resistances"            raid
//           <- FUN_1407E96D0 and FUN_1407E9D20, both
//              "character_title_class_bonuses"
//
// WHY THIS CAN WORK AT ALL. These are immediate-mode drawers: they push onto the
// global layout stack at DAT_141170A34, so they only mean anything inside the
// engine's own UI pass. We are already inside that pass in the guest_ui detours,
// currently returning without drawing anything -- so there is a legitimate
// moment, in the space we just cleared, to ask for a monster instead.
//
// THIS FILE IS STILL ONLY WATCHING. Two arguments, and which one is the Actor is
// not yet known. Calling a UI function with the arguments the wrong way round
// would fault inside the renderer, so the first version logs REAL calls and
// compares both arguments against the actors the battle already knows. The log
// then says which is which, and the drawing follows once it is a fact rather
// than a guess.

#include "monster_tooltip.h"
#include "seats.h"

#include <windows.h>

#include "../../third_party/minhook/include/MinHook.h"
#include "battle_probe.h"
#include "dd_offsets.h"
#include "hover_probe.h"
#include "monster_control.h"
#include "monster_view.h"
#include "net.h"
#include "controller.h"
#include "log.h"
#include "resolve.h"

namespace ddc {
namespace {

// FUN_1407E96D0 WAS THE WRONG FUNCTION: hooked on both sides, hovered enemies on
// both, and it was never called once. It sits on a path that reaches the
// resistance block, but not the path the hover panel takes.
//
// So hook the one function that CANNOT be missed when those resistances appear,
// and which RTTI already types for us:
//
//     ResistanceDisplay::SingleResistance(Actor const*, eResistanceType, vec2)
//
// Its first argument is an Actor by declaration, so nothing has to be guessed --
// and the detour also records its RETURN ADDRESS, which names the real drawer of
// the hover panel. One hook answers both questions the failed one was asked.
// SECOND MISS, SAME LESSON. ResistanceDisplay::SingleResistance was never called
// either, with the probe armed and an enemy hovered in a live raid. The hover
// panel does not go through ResistanceDisplay at all -- the call graph I was
// walking belongs to the town character sheet.
//
// Found instead by what the panel SAYS. The binary carries a whole family of
// layout keys for it -- monster_panel_monster_name, monster_panel_hp,
// monster_panel_monster_stats, monster_panel_resistances, monster_panel_skills
// -- and one function references them together, along with
// monster_tooltip_hp_format / prot / dodge / speed:
//
//     FUN_1406F6B30(this)      7803 bytes
//
// That is the panel in the screenshot, and it takes ONE argument: itself. So the
// creature it draws is a FIELD on the panel object, not a parameter -- which is
// the thing this build looks for, by scanning the object for a pointer that
// matches an actor the battle already knows. Same method that found the hovered
// actor: watch real memory during real play instead of reasoning about layout.
constexpr ptrdiff_t kMonsterPanelDraw = 0x705990;

// THE EXPERIMENT: can the HERO skill grid be pointed at a monster?
//
// FUN_1407A94C0 draws the raid skill bar -- it is the function that references
// "character_combat_skill_grid_layout" -- and it takes only `this`. So whichever
// creature it draws for is a FIELD on that panel, not an argument, exactly as it
// was for the monster sheet.
//
// If that field can be found, the question stops being a matter of opinion: set
// it to a monster and the engine either draws its skills, draws empty boxes, or
// faults. Nothing is written yet -- this only looks for the field and reports
// what it finds, because a wrong write here happens inside the renderer.
constexpr ptrdiff_t kHeroSkillGrid = 0x7B8350;

// Actor::GetSkill(this, byId, slot, level) -- Hero vtable slot 12.
//
//     if (byId) return FindById(this, slot);
//     outer  = *(this + 0x12B0); slots = outer+0xBD0 .. +0xBD8, 0x18 each
//     return slots[slot].begin + level * 0x508
//
// Four register arguments, so it can be detoured exactly. THIS is how monster
// skills reach the hero bar: the grid cannot be re-pointed at a monster (its
// creature is an id, not a pointer -- measured), but every skill it draws comes
// through here. While the guest's bar is drawing, hand back the commanded
// monster's skill for that slot instead.
//
// Safe because a skill record is a skill record: name (+0x08), id (+0x4C),
// category (+0x50) and the rank masks (+0x3A4/+0x3A8) live at the same offsets
// for monsters as for heroes. Only the ARRAY stride differs (0x4F8 against
// 0x508), and that stops mattering once one record has been chosen.
constexpr ptrdiff_t kActorGetSkill = 0x5CDEF0;

// FindActorByIndex(list, index) -- what Panel_Hero::ShowSelectedHero uses to
// turn its selected index into the creature it draws.
//
// THIS is the seam, and the reason the earlier attempts missed it: the panel
// holds an INDEX, not a pointer, so there was nothing to re-point; and it never
// calls Actor::GetSkill, so there was nothing to substitute at draw time. It
// resolves the creature once, here, through a lookup that is already
// actor-generic -- it searches the party first and then a second list at
// +0x48D0, which is the monsters.
//
// So while the guest's hero strip is being built, answer this with the monster
// being commanded. Everything the panel then draws -- portrait frame, name,
// skills -- is built from that creature by the engine's own code.
constexpr ptrdiff_t kFindActorByIndex = 0x60AF80;

using FindActorFn = uintptr_t (*)(uintptr_t list, int index);
FindActorFn g_find_original = nullptr;
bool g_in_hero_panel = false;
// The index Panel_Hero itself passes, read from panel+0xC8 -- the decompile of
// ShowSelectedHero shows it resolving its creature as
//     FindActorByIndex(list, *(int*)(this + 0xC8))
// so the call that matters is the one carrying THAT index, not the first call
// of any kind. The first trail capped at 24 calls and saw only index 0, which is
// some nested helper's question and not the panel's.
int g_hero_panel_index = -1;
bool g_substitution_faulted = false;
unsigned long g_actor_swaps = 0;

using GetSkillFn = uintptr_t (*)(uintptr_t self, char by_id, unsigned slot,
                                 unsigned long long level);
GetSkillFn g_getskill_original = nullptr;
bool g_in_grid = false;
unsigned long g_substituted = 0;

using BuildFn = void (*)(uintptr_t self);

BuildFn g_original = nullptr;
bool g_enabled = false;
// The panel object, captured when the engine draws it: the fade lives on the
// panel, not on the RaidDisplay.
uintptr_t g_panel = 0;

// Does this pointer name an actor the battle knows? That is what identifies the
// argument -- an address matching a live combatant is not a coincidence.
const ActorSlot* ActorFor(uintptr_t p) {
    if (!p) return nullptr;
    const ControllerTable& t = BattleControllers();
    for (int i = 0; i < t.count(); ++i) {
        if (t.slots()[i].actor == p) return &t.slots()[i];
    }
    return nullptr;
}

uintptr_t g_base = 0;

// Region-safe AND overflow-safe. The host crashed reading a page boundary during
// one of these scans, so the arithmetic gets checked too: at + n can wrap, and a
// wrapped comparison passes a check it should fail.
bool Readable(uintptr_t at, size_t n) {
    if (!at || n == 0) return false;
    if (at + n < at) return false;                 // wrapped: refuse
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<void*>(at), &mbi, sizeof(mbi))) return false;
    if (mbi.State != MEM_COMMIT) return false;
    const DWORD ok = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                     PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if (!(mbi.Protect & ok) || (mbi.Protect & PAGE_GUARD)) return false;
    const uintptr_t base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
    if (at < base) return false;
    const uintptr_t end = base + mbi.RegionSize;
    if (end < base) return false;
    return at + n <= end;
}

// Where and how large the monster sheet draws for a monster player, from
// ddcoop.ini; applied through the engine's own layout transform (below).
int g_panel_x = 0, g_panel_y = 0, g_panel_scale = 0;

// The engine's UI is immediate-mode: every panel pushes a 0x40-byte entry onto a
// stack indexed by DAT_141170A34, copied from its parent, and draws relative to
// it. Panel_Hero::Show does exactly that (see its decompilation).
//
// That stack is the way to both move AND enlarge this panel, which patching the
// layout position never could -- and the position turned out to live on the heap
// anyway, so there was no global to patch. We are already holding the stack at
// the moment the panel draws, because the banner detour calls it.
//
// These are the numbers a transform is made of.
constexpr ptrdiff_t kLayoutIndex = 0x11852F4;
constexpr ptrdiff_t kLayoutStack = 0x11854CC;
constexpr size_t    kLayoutEntry = 0x40;


// Borrow the transform for the engine's own draw of this panel.
//
// Returns the saved matrix (and the address it came from) so the caller can put
// it back: everything drawn after us uses that transform, so it is borrowed for
// one call, never left altered.
uintptr_t ApplyPanelTransform(float* saved) {
    if (!g_base || !Readable(g_base + kLayoutIndex, 4)) return 0;
    unsigned idx = 0;
    memcpy(&idx, reinterpret_cast<const void*>(g_base + kLayoutIndex), 4);
    if (idx > 64) return 0;
    const uintptr_t top = g_base + kLayoutStack + static_cast<size_t>(idx) * kLayoutEntry;
    if (!Readable(top, kLayoutEntry)) return 0;

    memcpy(saved, reinterpret_cast<const void*>(top), sizeof(float) * 16);
    volatile float* m = reinterpret_cast<volatile float*>(top);
    if (g_panel_scale > 0) {
        const float scale = static_cast<float>(g_panel_scale) / 100.0f;
        m[0] = saved[0] * scale;
        m[5] = saved[5] * scale;
    }
    if (g_panel_x > 0) m[12] = static_cast<float>(g_panel_x);
    if (g_panel_y > 0) m[13] = static_cast<float>(g_panel_y);
    return top;
}

// The last creature a question was opened for. Without this the panel flapped:
// a question closes for an instant between turns, MonsterControlAskingGuid()
// reads 0, and the fallback picked whichever monster came first in the table --
// so the bar said "Swine Drummer" while the panel showed a Carrion Eater.
unsigned g_last_asked = 0;


void BuildDetour(uintptr_t self) {
    g_panel = self;
    float saved[16] = {};
    const uintptr_t top = IControlMonsters() ? ApplyPanelTransform(saved) : 0;
    if (g_original) g_original(self);
    if (top) {
        __try {
            memcpy(reinterpret_cast<void*>(top), saved, sizeof(saved));
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
}

// The hero skill bar's draw. While it runs, GetSkillDetour answers with the
// commanded monster's skills.
using GridFn = void (*)(uintptr_t self);
GridFn g_grid_original = nullptr;

// The monster whose skills the guest's bar should show: the one being commanded.
uintptr_t CommandedMonster() {
    unsigned guid = MonsterControlAskingGuid();
    if (guid) {
        g_last_asked = guid;
    } else if (g_last_asked) {
        guid = g_last_asked;   // hold the last one rather than jumping
    }
    const ControllerTable& t = BattleControllers();
    // ONLY A CREATURE THE ENGINE STILL HAS (2026-10-24). The table is rebuilt at
    // turn boundaries, and a monster that dies is freed by the engine in between
    // (bs_after_turn_check_for_death): the last one asked about stayed in the
    // table, the hero strip was handed it, and the stat panel's buff check made a
    // virtual call through the freed object -- the Monsters player's game crashed
    // at the end of a fight, every few fights (dump 2026-10-24 08:01, Panel_Hero
    // -> stat panel 0x7D8C30 -> buff rule 0x5CE940). The engine's own live
    // actor array is the authority; nothing it no longer holds is offered.
    const uintptr_t battle = CurrentBattle();
    // The one being asked about, if there is one.
    if (guid) {
        for (int i = 0; i < t.count(); ++i) {
            const ActorSlot& c = t.slots()[i];
            if (!c.is_hero && c.guid == guid && ActorStillInBattle(battle, c.actor)) {
                return c.actor;
            }
        }
    }
    // Otherwise the first LIVING one we command. A corpse is still an actor in
    // the table and was being picked first -- the panel showed "Corpse, HP 7/7,
    // Stun 200%", which is true and useless.
    for (int i = 0; i < t.count(); ++i) {
        const ActorSlot& c = t.slots()[i];
        if (c.is_hero || c.controller != Controller::Local || !c.actor) continue;
        if (!ActorStillInBattle(battle, c.actor)) continue;   // freed: see above
        float hp = 0.0f;
        if (Readable(c.actor + off::kActor_CurrentHp, sizeof(hp))) {
            memcpy(&hp, reinterpret_cast<const void*>(c.actor + off::kActor_CurrentHp),
                   sizeof(hp));
        }
        if (hp <= 0.0f) continue;
        // By class, not by name: the name is in the player's language ("Cadavre").
        char cls[64] = {};
        ActorClassName(c.actor, cls, sizeof(cls));
        if (strstr(cls, "corpse") || (!cls[0] && _stricmp(c.name, "corpse") == 0)) continue;
        return c.actor;
    }
    return 0;
}

uintptr_t FindActorDetour(uintptr_t list, int index) {
    // EVERY CALL MADE WHILE THE STRIP DRAWS, with what it was asked and what it
    // answered.
    //
    // Substituting the first call was not enough: the swap happened, and the
    // panel still drew the hero. This lookup is called from several places, so
    // the one whose result the panel KEEPS has to be identified rather than
    // assumed. The trail below names it -- list, index, and the creature that
    // came back -- and the substitution then targets that call alone.
    // ONLY IN A LIVE BATTLE. The strip draws all the time, including in
    // corridors and the Hamlet, where the controller table is empty -- so every
    // lookup "returned nothing we know", every diagnostic was noise, and the
    // swap had no monster to offer. The whole previous trail was recorded
    // outside a fight.
    const bool ours = g_in_hero_panel && !g_substitution_faulted &&
                      IControlMonsters() && BattleIsLive();
    uintptr_t result = g_find_original ? g_find_original(list, index) : 0;

    if (ours) {
        const ActorSlot* got = ActorFor(result);
        const bool is_panels_own = (g_hero_panel_index >= 0 && index == g_hero_panel_index);

        if (is_panels_own || (got && got->is_hero)) {
            const uintptr_t monster = CommandedMonster();
            if (monster) {
                if (++g_actor_swaps == 1) {
                    Logf("hero panel: answered its own lookup with the commanded "
                         "monster instead of a hero");
                }
                return monster;
            }
        }
    }
    return result;
}

uintptr_t GetSkillDetour(uintptr_t self, char by_id, unsigned slot,
                         unsigned long long level) {
    if (g_in_grid && IControlMonsters() && !by_id) {
        const uintptr_t monster = CommandedMonster();
        if (monster) {
            const uintptr_t sk = MonsterSkillAt(monster, static_cast<int>(slot));
            if (sk) {
                if (++g_substituted == 1) {
                    Logf("skill bar: the guest's hero bar is being drawn from the "
                         "commanded monster's skills instead -- the engine's own "
                         "widget, showing what this side actually commands");
                }
                return sk;
            }
            // Past the monster's skill count: nothing, so the box draws empty
            // rather than showing a hero skill the guest cannot use.
            return 0;
        }
    }
    return g_getskill_original ? g_getskill_original(self, by_id, slot, level) : 0;
}

void GridDetour(uintptr_t self) {
    // Only while the bar is drawing: everything else that asks a hero for a
    // skill -- the battle itself included -- must get the hero's own answer.
    g_in_grid = true;
    if (g_grid_original) g_grid_original(self);
    g_in_grid = false;
}

} // namespace

// Called by guest_ui around the hero strip's own draw. Narrow on purpose: the
// substitution must not be live while anything else resolves an actor by index,
// or the battle itself would start seeing a monster where it expects a hero.
void SetInHeroPanel(bool inside) { g_in_hero_panel = inside; }

void SetHeroPanelIndex(int index) { g_hero_panel_index = index; }

// The engine-hover monster sheet was retired: pinning a monster into the
// engine's hovered-actor field crashed the guest in bs_turn_select_targets. The
// guest draws its own monster panel now (monster_panel.cpp).
void PollMonsterTooltip() {}

// Retired with the engine-hover monster sheet (see PollMonsterTooltip).
void PinMonsterForThisFrame() {}

// Draw the monster panel WITHOUT its container.
//
// The hero strip and the monster sheet both live inside Panel_Banner, and the
// banner draws them as children through virtual dispatch -- there is no call
// site to skip, so "hide one, keep the other" cannot be done by declining a
// call. What we do have is the monster panel's own draw function and, captured
// from the hook, the panel object it is called on.
//
// So the banner detour declines the whole banner as before, then calls this:
// one child, drawn by the engine, in the engine's own UI pass, with the hero
// strip never reached. It only draws while we are pinning a creature, so
// outside a monster's turn the space stays empty.
// Draw the monster sheet as the banner's child, when the banner itself is being
// suppressed.
//
// The two-sheets-at-once episode was a CONFIGURATION problem, not a structural
// one: the banner was allowed to draw (mask 3) AND we drew a copy. The banner
// hosts both the hero strip and the monster sheet, so hiding it to remove the
// hero content also removes the sheet -- and this is what puts the sheet back,
// alone. With the banner allowed, this is not called at all.
void DrawPinnedMonsterPanel() {
    // WITHDRAWN, for the second and final time -- with the evidence this time.
    //
    // The engine draws this sheet itself even with the banner suppressed: a
    // screenshot shows it bottom right while OUR copy appeared top left, over
    // the quest banner, because a child drawn outside its parent's pass lands
    // wherever the layout cursor happens to be.
    //
    // It was restored earlier on the belief that hiding the banner removed the
    // sheet. That was true of an older build, where the sheet only ever drew
    // because the panel had never been captured and the banner was still being
    // allowed through. Once pinning and the fade worked, the engine's own draw
    // was enough on its own.
    return;
}

bool InstallMonsterTooltip(const Resolver& res, int enabled, int fade_hunt,
                           int panel_x, int panel_y, int panel_scale) {
    if (!enabled) return false;

    // GUEST ONLY. This hook exists to drive the guest's monster panel; on the
    // host it only ever scanned memory for research. It crashed the host at raid
    // start doing exactly that -- ACCESS_VIOLATION inside our own dll, reading a
    // page boundary -- and the host is the machine running the real campaign.
    //
    // Same judgement as guest_ui: a probe that cannot change what this side does
    // has no business being in this side's process.
    if (CurrentRole() != Role::Guest) {
        Logf("tooltip: not installed -- this side is the %s, and the monster panel "
             "is only driven on the guest", RoleName(CurrentRole()));
        return false;
    }
    (void)fade_hunt;   // the [diag] fade hunt answered and was removed 2026-12-06
    g_panel_x = panel_x;
    g_panel_y = panel_y;
    g_panel_scale = panel_scale;
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) {
        Logf("tooltip: MH_Initialize failed (%d)", static_cast<int>(init));
        return false;
    }
    g_base = res.module_base();
    const uintptr_t fn = g_base + kMonsterPanelDraw;
    void* orig = nullptr;
    if (MH_CreateHook(reinterpret_cast<void*>(fn), reinterpret_cast<void*>(&BuildDetour),
                      &orig) != MH_OK ||
        MH_EnableHook(reinterpret_cast<void*>(fn)) != MH_OK) {
        Logf("tooltip: could not hook the monster panel at %p",
             reinterpret_cast<void*>(fn));
        return false;
    }
    g_original = reinterpret_cast<BuildFn>(orig);
    g_enabled = true;

    // The hero skill bar: while it draws, GetSkillDetour shows monster skills.
    void* grid = nullptr;
    const uintptr_t grid_fn = g_base + kHeroSkillGrid;
    if (MH_CreateHook(reinterpret_cast<void*>(grid_fn), reinterpret_cast<void*>(&GridDetour),
                      &grid) == MH_OK &&
        MH_EnableHook(reinterpret_cast<void*>(grid_fn)) == MH_OK) {
        g_grid_original = reinterpret_cast<GridFn>(grid);
        Logf("skill bar substitution ready");
    }

    void* fa = nullptr;
    const uintptr_t fa_fn = g_base + kFindActorByIndex;
    if (MH_CreateHook(reinterpret_cast<void*>(fa_fn), reinterpret_cast<void*>(&FindActorDetour),
                      &fa) == MH_OK &&
        MH_EnableHook(reinterpret_cast<void*>(fa_fn)) == MH_OK) {
        g_find_original = reinterpret_cast<FindActorFn>(fa);
        Logf("hero panel substitution ON  rva=0x%llX -- while the guest's hero strip "
             "is built, the creature it asks for is the monster being commanded",
             static_cast<unsigned long long>(kFindActorByIndex));
    }

    void* gs = nullptr;
    const uintptr_t gs_fn = g_base + kActorGetSkill;
    if (MH_CreateHook(reinterpret_cast<void*>(gs_fn), reinterpret_cast<void*>(&GetSkillDetour),
                      &gs) == MH_OK &&
        MH_EnableHook(reinterpret_cast<void*>(gs_fn)) == MH_OK) {
        g_getskill_original = reinterpret_cast<GetSkillFn>(gs);
        Logf("skill substitution ON  Actor::GetSkill rva=0x%llX -- while the guest's "
             "skill bar draws, it is answered with the commanded monster's skills",
             static_cast<unsigned long long>(kActorGetSkill));
    }
    Logf("monster sheet: hooked, so it can be moved and resized for a monster player");
    return true;
}

bool MonsterPanelKnown() { return g_panel != 0; }

} // namespace ddc
