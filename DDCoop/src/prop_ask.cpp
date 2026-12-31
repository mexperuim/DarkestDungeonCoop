// prop_ask.cpp -- a guest's traps and curios, done by the host. See prop_ask.h.
//
// Engine facts (build 6AE4C882, read 2026-12-29/30; names from the game's own asserts):
//  - Every click on a thing in the dungeon ends in RaidDisplay::InteractWithTrap (0x774410)
//    or RaidDisplay::InteractWithProp (0x7747C0). Both act for the CURRENT hero, Raid+0x438.
//  - They ask CanInteractWithTrap (0x7742E0) / 0x774650: is the party next to it, is it
//    still there. The host uses these same checks for a guest's request.
//  - What happens then is the event overlay, RaidDisplay+0x20B8: +0x6A0 the curio, +0xD70 the
//    trap, +0xD78 the hero (0: the current one), +0x76C.. the item, +0x778 by hand, +0xD88 its
//    state: 0 none, 1-2 open, 3 closing.
//  - OpenCurio (0x712B70) with "by hand", or with an item given before the next frame, goes
//    straight to InvestigateCurio (0x7111E0) and draws no window. The game does this itself
//    for a hero with a compulsion.
//  - A used curio is prop->vfunc[10](prop, 0, 1) and its tile emptied; a spent trap has its
//    "can be clicked" flag, +0x123, cleared.
#include "prop_ask.h"

#include <windows.h>
#include <cstdio>
#include <cstring>

#include "MinHook.h"
#include "battle_probe.h"
#include "controller.h"
#include "dd_offsets.h"
#include "game_state.h"
#include "hero_say.h"
#include "hover_probe.h"      // RaidDisplayPtr
#include "ini_gate.h"
#include "item_sync.h"
#include "log.h"
#include "net.h"
#include "resolve.h"
#include "seats.h"
#include "window_label.h"

namespace ddc {
namespace {

constexpr ptrdiff_t kInteractTrap = 0x774410, kInteractProp = 0x7747C0;
constexpr ptrdiff_t kHiddenDoor = 0x7745E0;               // RaidDisplay::InteractWithHiddenDoor
constexpr ptrdiff_t kCanTrap = 0x7742E0, kCanProp = 0x774650;
constexpr ptrdiff_t kInvestigate = 0x7111E0, kOpenCurio = 0x712B70, kItemOnCurio = 0x712E40;
constexpr ptrdiff_t kHeroDeselectSkill = 0x5CDF70;
constexpr ptrdiff_t kVtCurioLeave = 0xEC8508;         // the curio window's X, a closure holding the event
constexpr ptrdiff_t kDisplay_Event = 0x20B8, kDisplay_Popup = 0x2F10, kDisplay_HeroPage = 0x3F88;
constexpr ptrdiff_t kDisplay_State = 0x40B0, kDisplay_StateTime = 0x4110;
constexpr ptrdiff_t kEvent_Curio = 0x6A0, kEvent_ItemType = 0x76C, kEvent_ItemId = 0x770, kEvent_ItemIndex = 0x774;
constexpr ptrdiff_t kEvent_ByHand = 0x778, kEvent_Hero = 0xD78, kEvent_State = 0xD88;
constexpr ptrdiff_t kProp_Kind = 0x0C, kProp_Live = 0x10, kProp_Type = 0xC8;
constexpr ptrdiff_t kProp_X = 0xE0, kProp_Clickable = 0x123, kProp_HasWindow = 0x124, kProp_Name = 0x125;
constexpr int kCurio = 0, kTrap = 2;                  // 1 is a door, 3 an obstacle: the host's
constexpr ptrdiff_t kArea_PropsBegin = 0x118, kArea_PropsEnd = 0x120;
constexpr ptrdiff_t kRaid_CurrentHero = 0x438, kRaid_Battle = 0x4B20, kRaid_Area = 0x55D0;
constexpr ptrdiff_t kRaid_PartyBegin = 0x08, kRaid_PartyEnd = 0x10;
constexpr ptrdiff_t kRaid_CampPhase = 0x5118;
constexpr ptrdiff_t kHero_ChosenSkill = 0x141C;

enum Use : uint8_t { kByHand = 0, kWithItem = 1, kDisarm = 2 };
enum Why : uint8_t { kDone = 0, kNotYours, kGone, kSpent, kFight, kNoItem, kHostOnly };

const char* WhyText(uint8_t w) {
    switch (w) {
    case kNotYours: return "I'm not your hero.";
    case kGone:     return "We've already moved on.";
    case kSpent:    return "There's nothing left to do there.";
    case kFight:    return "Not now, we're fighting!";
    case kNoItem:   return "We don't have that any more.";
    case kHostOnly: return "The host handles curios and traps in this game.";
    default:        return "That didn't work.";
    }
}

uintptr_t g_base = 0;
template <typename T> T& At(uintptr_t p, ptrdiff_t off) { return *reinterpret_cast<T*>(p + off); }

using TrapFn = uint64_t (*)(uintptr_t display, uintptr_t prop);
using PropFn = uint64_t (*)(uintptr_t display, uintptr_t prop, int which, char near_only);
using InvestigateFn = void (*)(uintptr_t event);
TrapFn g_trap_orig = nullptr;
PropFn g_prop_orig = nullptr;
TrapFn g_door_orig = nullptr;
InvestigateFn g_investigate_orig = nullptr;

uintptr_t Raid() { return At<uintptr_t>(g_base, off::kGlobal_Raid); }
int PartySize(uintptr_t raid) {
    return static_cast<int>((At<uintptr_t>(raid, kRaid_PartyEnd) - At<uintptr_t>(raid, kRaid_PartyBegin)) / 8);
}
uintptr_t PartyHero(uintptr_t raid, int i) {
    return i >= 0 && i < PartySize(raid) ? At<uintptr_t>(At<uintptr_t>(raid, kRaid_PartyBegin), i * 8) : 0;
}
int PlaceOfGuid(uintptr_t raid, unsigned guid) {
    for (int i = 0; i < PartySize(raid); ++i) if (ActorGuid(PartyHero(raid, i)) == guid) return i;
    return -1;
}
int SeatOf(unsigned guid) {
    UnitRow rows[12] = {};
    const int n = SeatUnitRows(rows, 12);
    for (int i = 0; i < n; ++i) if (rows[i].is_hero && rows[i].wire_guid == guid) return rows[i].seat;
    return -1;
}
bool Mine(uintptr_t hero) { return hero && SeatOf(ActorGuid(hero)) == static_cast<int>(NetMyPlayer()); }

// The hero a guest acts with: the one it has selected if that is its own, else its first.
uintptr_t MyHero(uintptr_t raid) {
    const uintptr_t now = At<uintptr_t>(raid, kRaid_CurrentHero);
    if (Mine(now)) return now;
    for (int i = 0; i < PartySize(raid); ++i) if (Mine(PartyHero(raid, i))) return PartyHero(raid, i);
    return 0;
}

unsigned NameHash(uintptr_t prop) {
    unsigned h = 0;
    for (const char* c = reinterpret_cast<const char*>(prop + kProp_Name); *c; ++c) h = h * 0x35 + static_cast<unsigned char>(*c);
    return h;
}

bool Reachable(uintptr_t raid, uintptr_t display, uintptr_t prop) {
    if (At<int>(raid, kRaid_Battle) || !At<char>(prop, kProp_Clickable)) return false;
    if (At<int>(prop, kProp_Kind) == kTrap) return (reinterpret_cast<TrapFn>(g_base + kCanTrap)(display, prop) & 0xFF) != 0;
    using CanFn = bool (*)(uintptr_t, uintptr_t, char);
    return reinterpret_cast<CanFn>(g_base + kCanProp)(display, prop, 1);
}

// Curios and traps; doors (1) and obstacles (3) are the host's.
bool ForGuests(uintptr_t prop) { return At<int>(prop, kProp_Kind) == kCurio || At<int>(prop, kProp_Kind) == kTrap; }

uintptr_t InReach(uintptr_t raid, uintptr_t display) {
    const uintptr_t area = At<uintptr_t>(raid, kRaid_Area);
    for (uintptr_t p = area ? At<uintptr_t>(area, kArea_PropsBegin) : 0; p && p < At<uintptr_t>(area, kArea_PropsEnd); p += 8) {
        const uintptr_t prop = At<uintptr_t>(p, 0);
        if (prop && ForGuests(prop) && Reachable(raid, display, prop)) return prop;
    }
    return 0;
}

// The same thing on another PC: its area, what it is called, and where it stands.
uintptr_t FindProp(uintptr_t raid, int area_index, unsigned name, float x) {
    const uintptr_t area = At<uintptr_t>(raid, kRaid_Area);
    if (!area || At<int>(area, off::kArea_Index) != area_index) return 0;
    uintptr_t best = 0;
    float off_by = 360.0f;                       // half a tile: a trap stands a little differently on each PC
    for (uintptr_t p = At<uintptr_t>(area, kArea_PropsBegin); p && p < At<uintptr_t>(area, kArea_PropsEnd); p += 8) {
        const uintptr_t prop = At<uintptr_t>(p, 0);
        if (!prop || NameHash(prop) != name) continue;
        const float d = At<float>(prop, kProp_X) - x;
        if (d < off_by && d > -off_by) { best = prop; off_by = d < 0 ? -d : d; }
    }
    return best;
}

const char* IniPath() {
    static char ini[MAX_PATH] = {};
    if (!ini[0]) {
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
    }
    return ini;
}
int g_may = -1;

// What the game does when a hero is clicked in the dungeon.
void SelectHero(uintptr_t raid, uintptr_t display, uintptr_t hero) {
    int place = 0;
    while (place < PartySize(raid) && PartyHero(raid, place) != hero) ++place;
    if (place >= PartySize(raid) || At<uintptr_t>(raid, kRaid_CurrentHero) == hero) return;
    At<int>(hero, kHero_ChosenSkill) = -1;
    if (!At<int>(raid, kRaid_Battle)) reinterpret_cast<void (*)(uintptr_t, int, char)>(g_base + kHeroDeselectSkill)(hero, -1, 1);
    At<uintptr_t>(raid, kRaid_CurrentHero) = hero;
    int page = PartySize(raid) - place - 1;
    const int pages = At<int>(display, kDisplay_HeroPage + 4);
    if (page > pages) page = pages - 1;
    At<int>(display, kDisplay_HeroPage) = page < 0 ? 0 : page;
}

// ---- guest ---------------------------------------------------------------------------

uint32_t g_ask_id = 0, g_my_ask = 0;

bool GuestHere() { return CurrentRole() == Role::Guest && NetPeerConnected() && CurrentGameState() == 8 && !BattleIsLive(); }

void Ask(uintptr_t raid, uintptr_t prop, Use use, unsigned item_type, unsigned item_id) {
    const uintptr_t hero = MyHero(raid);
    if (g_my_ask) return;                            // one at a time
    if (!hero) {
        ActorSay(At<uintptr_t>(raid, kRaid_CurrentHero), "ddcoop_prop", WhyText(kNotYours));
        return;
    }
    PropAskMsg m{};
    m.id = g_my_ask = ++g_ask_id;
    m.hero = ActorGuid(hero);
    m.area = At<int>(At<uintptr_t>(raid, kRaid_Area), off::kArea_Index);
    m.name = NameHash(prop);
    m.x = At<float>(prop, kProp_X);
    m.use = use;
    m.item_type = item_type;
    m.item_id = item_id;
    SendPropAsk(m);
    char who[48] = {};
    ActorName(hero, who, sizeof(who));
    Logf("prop: asked the host: %s %s \"%s\"%s", who, use == kDisarm ? "disarms" : "uses",
         reinterpret_cast<const char*>(prop + kProp_Name), use == kWithItem ? " with an item" : "");
}

uint64_t TrapDetour(uintptr_t display, uintptr_t prop) {
    if (!GuestHere()) return g_trap_orig(display, prop);
    __try {
        if (Reachable(Raid(), display, prop)) Ask(Raid(), prop, kDisarm, 0, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return 0;
}

// A hidden door leads somewhere: the host's to open.
uint64_t HiddenDoorDetour(uintptr_t display, uintptr_t tile) {
    return GuestHere() ? 0 : g_door_orig(display, tile);
}

uint64_t PropDetour(uintptr_t display, uintptr_t prop, int which, char near_only) {
    if (!GuestHere()) return g_prop_orig(display, prop, which, near_only);
    __try {
        const uintptr_t raid = Raid();
        if (which != 0 || At<int>(prop, kProp_Kind) != kCurio || !Reachable(raid, display, prop) || g_my_ask) return 0;
        const uintptr_t type = At<uintptr_t>(prop, kProp_Type);
        const bool window = At<char>(prop, kProp_HasWindow) && (!type || At<char>(type, 0x649));
        if (!window) { Ask(raid, prop, kByHand, 0, 0); return 0; }   // the game would act at once
        const uintptr_t me = MyHero(raid);
        if (!me) { ActorSay(At<uintptr_t>(raid, kRaid_CurrentHero), "ddcoop_prop", WhyText(kNotYours)); return 0; }
        SelectHero(raid, display, me);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
    return g_prop_orig(display, prop, which, near_only);             // its window: only a choice so far
}

void InvestigateDetour(uintptr_t event) {
    if (!GuestHere()) { g_investigate_orig(event); return; }
    __try {
        const uintptr_t raid = Raid(), prop = At<uintptr_t>(event, kEvent_Curio);
        const unsigned type = At<unsigned>(event, kEvent_ItemType), id = At<unsigned>(event, kEvent_ItemId);
        // Nothing chosen is left in the window: it closes as with its X.
        At<unsigned>(event, kEvent_ItemType) = 0;
        At<unsigned>(event, kEvent_ItemId) = 0;
        At<unsigned>(event, kEvent_ItemIndex) = 0;
        At<char>(event, kEvent_ByHand) = 0;
        if (prop) Ask(raid, prop, type ? kWithItem : kByHand, type, id);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// ---- host ----------------------------------------------------------------------------

struct Pending { PropAskMsg m; uint8_t from; };
Pending g_asks[16] = {};
int g_ask_count = 0;
uintptr_t g_give_back = 0;       // the hero the host had selected, while a guest's request runs

void Answer(const Pending& a, uint8_t why) {
    PropAnswerMsg r{};
    r.id = a.m.id;
    r.hero = a.m.hero;
    r.why = why;
    SendPropAnswer(a.from, r);
    if (why) Logf("prop: %s's request was not done -- %s", PlayerName(a.from), WhyText(why));
}

bool Quiet(uintptr_t raid, uintptr_t display) {
    return At<int>(display + kDisplay_Event, kEvent_State) == 0 && At<int>(display, kDisplay_Popup) == 0 &&
           At<int>(display, kDisplay_State) == 2 && !At<int>(raid, kRaid_Battle);
}

void Serve(uintptr_t raid, uintptr_t display) {
    const Pending a = g_asks[0];
    memmove(g_asks, g_asks + 1, sizeof(Pending) * --g_ask_count);
    if (!GuestsMayUseProps()) return Answer(a, kHostOnly);
    const uintptr_t hero = PartyHero(raid, PlaceOfGuid(raid, a.m.hero));
    if (!hero || SeatOf(a.m.hero) != a.from) return Answer(a, kNotYours);
    const uintptr_t prop = FindProp(raid, a.m.area, a.m.name, a.m.x);
    if (!prop) return Answer(a, kGone);
    if (!At<char>(prop, kProp_Clickable) || !At<char>(prop, kProp_Live)) return Answer(a, kSpent);
    if (a.m.use > kDisarm || (At<int>(prop, kProp_Kind) == kTrap) != (a.m.use == kDisarm) || !ForGuests(prop)) return Answer(a, kSpent);
    if (!Reachable(raid, display, prop)) return Answer(a, kGone);
    if (a.m.use == kWithItem && !PartyHasItem(a.m.item_type, a.m.item_id)) return Answer(a, kNoItem);

    const uintptr_t was = At<uintptr_t>(raid, kRaid_CurrentHero);
    SelectHero(raid, display, hero);
    if (was != hero) g_give_back = was;
    char who[48] = {};
    ActorName(hero, who, sizeof(who));
    Logf("prop: %s: %s %s \"%s\"%s", PlayerName(a.from), who, a.m.use == kDisarm ? "disarms" : "uses",
         reinterpret_cast<const char*>(prop + kProp_Name), a.m.use == kWithItem ? " with an item" : "");
    bool ok = true;
    if (a.m.use == kDisarm) {
        ok = (g_trap_orig(display, prop) & 0xFF) != 0;
    } else {
        const uintptr_t type = At<uintptr_t>(prop, kProp_Type);
        if (!(At<char>(prop, kProp_HasWindow) && (!type || At<char>(type, 0x649)))) {
            ok = (g_prop_orig(display, prop, 0, 0) & 0xFF) != 0;
        } else {
            At<int>(display, kDisplay_State) = 3;
            At<uint64_t>(display, kDisplay_StateTime) = 0;
            const uintptr_t event = display + kDisplay_Event;
            At<uintptr_t>(event, kEvent_Hero) = hero;
            using OpenFn = void (*)(uintptr_t, uintptr_t, int, char, const char*);
            reinterpret_cast<OpenFn>(g_base + kOpenCurio)(event, prop, 0, a.m.use == kByHand ? 1 : 0, nullptr);
            // An item goes on the open curio before the window is ever drawn, as a click on it would.
            if (a.m.use == kWithItem) ok = UseItemAsClicked(hero, a.m.item_type, a.m.item_id);
        }
    }
    Answer(a, ok ? kDone : kSpent);
}

// Things that were usable a moment ago and are not now: tell the guests, so theirs look it.
struct Watched { uintptr_t prop; bool usable; };
Watched g_watch[48] = {};
int g_watch_count = 0;
uintptr_t g_watch_area = 0;

void WatchProps(uintptr_t raid) {
    const uintptr_t area = At<uintptr_t>(raid, kRaid_Area);
    if (area != g_watch_area) { g_watch_area = area; g_watch_count = 0; }
    if (!area) return;
    int n = 0;
    for (uintptr_t p = At<uintptr_t>(area, kArea_PropsBegin); p && p < At<uintptr_t>(area, kArea_PropsEnd) && n < 48; p += 8, ++n) {
        const uintptr_t prop = At<uintptr_t>(p, 0);
        const bool usable = prop && ForGuests(prop) && At<char>(prop, kProp_Clickable) && At<char>(prop, kProp_Live);
        if (n < g_watch_count && g_watch[n].prop == prop && g_watch[n].usable && !usable && prop) {
            PropDoneMsg m{};
            m.area = At<int>(area, off::kArea_Index);
            m.name = NameHash(prop);
            m.x = At<float>(prop, kProp_X);
            SendPropDone(m);
            Logf("prop: \"%s\" is used up -- telling the other games", reinterpret_cast<const char*>(prop + kProp_Name));
        }
        g_watch[n] = {prop, usable};
    }
    g_watch_count = n;
}

// The developer's log: what the party can reach (tests stop walking on it).
void NoteReach(uintptr_t raid, uintptr_t display) {
    static uintptr_t last = 0;
    if (!LogVerbose()) return;
    const uintptr_t now = InReach(raid, display);
    if (now == last) return;
    last = now;
    if (now) LogV("prop: within reach: \"%s\" (kind %d)", reinterpret_cast<const char*>(now + kProp_Name), At<int>(now, kProp_Kind));
    else LogV("prop: nothing within reach");
}

template <typename Fn>
bool Hook(ptrdiff_t rva, Fn detour, Fn* orig, const char* what) {
    void* o = nullptr;
    void* at = reinterpret_cast<void*>(g_base + rva);
    if (MH_CreateHook(at, reinterpret_cast<void*>(detour), &o) != MH_OK || MH_EnableHook(at) != MH_OK) {
        Logf("prop: could not hook %s -- guests cannot use curios and traps", what);
        return false;
    }
    *orig = reinterpret_cast<Fn>(o);
    return true;
}

} // namespace

bool DungeonStandsStill() {
    __try {
        const uintptr_t display = CurrentGameState() == 8 ? RaidDisplayPtr() : 0;
        const uintptr_t raid = At<uintptr_t>(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)), off::kGlobal_Raid);
        return raid && display && Quiet(raid, display);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool GuestsMayUseProps() {
    if (g_may < 0) g_may = DdcIniInt("coop", "guest_props", 1, IniPath()) != 0;
    return g_may == 1;
}
void SetGuestsMayUseProps(bool on) {
    g_may = on;
    WritePrivateProfileStringA("coop", "guest_props", on ? "1" : "0", IniPath());
    Logf("prop: guests %s use curios and disarm traps with their own heroes", on ? "may" : "may not");
}

bool PropClickAllowed(int x, int y) {
    if (!g_prop_orig || !GuestHere()) return false;
    int w = 0, h = 0;
    if (!GetWindowMetrics(&w, &h) || w <= 0 || h <= 0) return false;
    float lx = 0, ly = 0;
    WindowToLayout(static_cast<float>(x), static_cast<float>(y), w, h, &lx, &ly);
    __try {
        const uintptr_t raid = Raid(), display = RaidDisplayPtr();
        if (!raid || !display) return false;
        const uintptr_t event = display + kDisplay_Event;
        if (At<uintptr_t>(event, kEvent_Curio) && At<int>(event, kEvent_State) == 2) {   // its window: hand and X
            return lx >= 1130 && lx <= 1570 && ly >= 150 && ly <= 640;
        }
        // In the scene only with something for a guest in reach. The press may land on anything
        // there, but whatever a click can start on a guest is one of the hooks here: curios and
        // traps become requests, doors and hidden doors stay shut, a hero is only selected.
        if (At<int>(display, kDisplay_State) != 2 || lx < 200 || lx > 1720 || ly < 230 || ly > 730) return false;
        return InReach(raid, display) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool PackClickAllowed(int x, int y) {
    if (!g_prop_orig || !GuestHere()) return false;
    int w = 0, h = 0;
    if (!GetWindowMetrics(&w, &h) || w <= 0 || h <= 0) return false;
    float lx = 0, ly = 0;
    WindowToLayout(static_cast<float>(x), static_cast<float>(y), w, h, &lx, &ly);
    if (lx < 970 || lx > 1640 || ly < 735 || ly > 1065) return false;
    __try {
        const uintptr_t raid = Raid(), display = RaidDisplayPtr();
        if (!raid || !display) return false;
        const uintptr_t event = display + kDisplay_Event;
        return (At<uintptr_t>(event, kEvent_Curio) && At<int>(event, kEvent_State) == 2) || At<int>(display, kDisplay_State) == 2;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool CurioTakesItem(uintptr_t item) {
    if (!g_prop_orig || !GuestHere() || !item) return false;
    __try {
        const uintptr_t display = RaidDisplayPtr(), event = display ? display + kDisplay_Event : 0;
        if (!event || !At<uintptr_t>(event, kEvent_Curio) || At<int>(event, kEvent_State) != 2) return false;
        // The game's own step for it. It only notes the item in the window; nothing is spent.
        reinterpret_cast<uint64_t (*)(uintptr_t, uintptr_t)>(g_base + kItemOnCurio)(event, item);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

bool CurioHasItem() {
    __try {
        const uintptr_t display = RaidDisplayPtr(), event = display ? display + kDisplay_Event : 0;
        return event && At<uintptr_t>(event, kEvent_Curio) && At<unsigned>(event, kEvent_ItemType) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

#ifdef DDCOOP_DEV
// [diag] test_bad_asks=1, one guest: requests no honest game sends. Each must be refused and
// none may hurt the host.
void SendBadAsks(uintptr_t raid) {
    static int step = -1, frame = 0;
    if (step < 0) step = DdcIniInt("diag", "test_bad_asks", 0, IniPath()) == 1 ? 0 : 99;
    if (step > 8 || !InReach(raid, RaidDisplayPtr()) || ++frame % 20) return;   // one at a time
    const uintptr_t prop = InReach(raid, RaidDisplayPtr());
    unsigned others = 0;
    for (int i = 0; i < PartySize(raid); ++i) if (!Mine(PartyHero(raid, i))) others = ActorGuid(PartyHero(raid, i));
    PropAskMsg m{};
    m.area = At<int>(At<uintptr_t>(raid, kRaid_Area), off::kArea_Index);
    m.name = NameHash(prop);
    m.x = At<float>(prop, kProp_X);
    const unsigned me = ActorGuid(MyHero(raid));
    struct { unsigned hero; int area; unsigned name; float x; uint8_t use; } bad[] = {
        {99999, m.area, m.name, m.x, 0},          // no such hero
        {others, m.area, m.name, m.x, 0},         // somebody else's
        {me, 77777, m.name, m.x, 0},              // no such place
        {me, m.area, 12345, m.x, 0},              // no such thing
        {me, m.area, m.name, 1.0e30f, 0},         // nowhere
        {me, m.area, m.name, m.x, 2},             // disarm a curio
        {me, m.area, m.name, m.x, 1},             // with an item that does not exist
        {me, m.area, m.name, m.x, 200},           // no such use
    };
    if (step < 8) {
        const auto& b = bad[step];
        m.id = 1000 + step; m.hero = b.hero; m.area = b.area; m.name = b.name; m.x = b.x; m.use = b.use;
        m.item_type = m.item_id = 4242;
        SendPropAsk(m);
    } else {
        CampAskMsg c{};
        c.id = 1; c.performer = 99999; c.skill_id = 7; c.target = 99999;
        SendCampAsk(c);
        Logf("prop: TEST -- sent 8 bad requests and a camping skill away from any camp");
    }
    ++step;
}
#endif

void PollPropAsk() {
    if (!g_prop_orig) return;
    const bool in_raid = CurrentGameState() == 8 && NetPeerConnected();
    __try {
        const uintptr_t raid = in_raid ? Raid() : 0, display = in_raid ? RaidDisplayPtr() : 0;
        if (raid && display) NoteReach(raid, display);
        if (CurrentRole() == Role::Host) {
            if (!raid || !display) { g_ask_count = 0; g_give_back = 0; g_watch_area = 0; return; }
            WatchProps(raid);
            while (g_ask_count && BattleIsLive()) {
                const Pending a = g_asks[0];
                memmove(g_asks, g_asks + 1, sizeof(Pending) * --g_ask_count);
                Answer(a, kFight);
            }
            if (!Quiet(raid, display)) return;          // one event at a time; the others wait
            if (g_give_back) {                          // done: the host has its own hero selected again
                for (int i = 0; i < PartySize(raid); ++i) if (PartyHero(raid, i) == g_give_back) SelectHero(raid, display, g_give_back);
                char who[48] = {};
                ActorName(At<uintptr_t>(raid, kRaid_CurrentHero), who, sizeof(who));
                LogV("prop: the host has %s selected again", who);
                g_give_back = 0;
            }
            if (g_ask_count) Serve(raid, display);
            return;
        }
        if (CurrentRole() != Role::Guest) return;
        if (!raid || !display) { g_my_ask = 0; return; }
#ifdef DDCOOP_DEV
        SendBadAsks(raid);
#endif
        // A guest's screen shows its own hero, not the one that leads: whose items and skills
        // it sees is whose it can use. Looking at the others stays possible while something is
        // in reach (heroes can be clicked then).
        // Not at the campfire: there a guest may look at any hero (camp_ask.cpp).
        if (At<int>(raid, kRaid_CampPhase) == 0 && Quiet(raid, display) && !Mine(At<uintptr_t>(raid, kRaid_CurrentHero)) && !InReach(raid, display)) {
            if (const uintptr_t me = MyHero(raid)) SelectHero(raid, display, me);
        }
        // The party walked on, or a fight began: a curio window still open here closes, as with its X.
        const uintptr_t event = display + kDisplay_Event, prop = At<uintptr_t>(event, kEvent_Curio);
        if (prop && At<int>(event, kEvent_State) == 2 && (BattleIsLive() || !Reachable(raid, display, prop))) {
            uintptr_t closure[2] = {g_base + kVtCurioLeave, event};
            reinterpret_cast<void (*)(uintptr_t)>(At<uintptr_t>(closure[0], 0x10))(reinterpret_cast<uintptr_t>(closure));
            Logf("prop: the party moved on -- the curio's window here is closed");
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static bool said = false;
        if (!said) { said = true; Logf("prop: reading the dungeon raised an exception"); }
    }
}

void OnPeerPropAsk(uint8_t from, const PropAskMsg& m) {
    if (CurrentRole() != Role::Host) return;
    const Pending a{m, from};
    int theirs = 0;
    for (int i = 0; i < g_ask_count; ++i) theirs += g_asks[i].from == from;
    if (theirs >= 2 || g_ask_count >= 16 || !g_prop_orig) { Answer(a, kSpent); return; }
    g_asks[g_ask_count++] = a;
}

void OnPeerPropAnswer(const PropAnswerMsg& m) {
    if (CurrentRole() != Role::Guest || m.id != g_my_ask) return;
    g_my_ask = 0;
    if (!m.why) { Logf("prop: the host did it"); return; }
    Logf("prop: the host did not do it -- %s", WhyText(m.why));
    __try {
        const uintptr_t raid = Raid();
        if (raid) if (const uintptr_t h = PartyHero(raid, PlaceOfGuid(raid, m.hero))) ActorSay(h, "ddcoop_prop", WhyText(m.why));
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void OnPeerPropDone(const PropDoneMsg& m) {
    if (CurrentRole() != Role::Guest || !g_prop_orig) return;
    __try {
        const uintptr_t raid = Raid(), prop = raid ? FindProp(raid, m.area, m.name, m.x) : 0;
        if (!prop || !At<char>(prop, kProp_Clickable) || !At<char>(prop, kProp_Live)) return;
        // What the game does here when it is used: a curio opens, and neither can be clicked again.
        if (At<int>(prop, kProp_Kind) != kTrap) {
            reinterpret_cast<void (*)(uintptr_t, int, int)>(At<uintptr_t>(At<uintptr_t>(prop, 0), 0x50))(prop, 0, 1);
        }
        At<char>(prop, kProp_Clickable) = 0;
        Logf("prop: \"%s\" is used up here too", reinterpret_cast<const char*>(prop + kProp_Name));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("prop: showing it as used raised an exception");
    }
}

bool InstallPropAsk(const Resolver& res) {
    g_base = res.module_base();
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) return false;
    PropFn prop = nullptr;
    if (!Hook<TrapFn>(kInteractTrap, &TrapDetour, &g_trap_orig, "traps") ||
        !Hook<TrapFn>(kHiddenDoor, &HiddenDoorDetour, &g_door_orig, "hidden doors") ||
        !Hook<InvestigateFn>(kInvestigate, &InvestigateDetour, &g_investigate_orig, "the curio window") ||
        !Hook<PropFn>(kInteractProp, &PropDetour, &prop, "curios")) return false;
    g_prop_orig = prop;
    return true;
}

} // namespace ddc
