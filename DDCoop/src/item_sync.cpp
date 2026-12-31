#include "item_sync.h"
#include "camp_probe.h"
#include "ini_gate.h"

#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "MinHook.h"
#include "battle_probe.h"
#include "controller.h"
#include "dd_offsets.h"
#include "game_state.h"
#include "log.h"
#include "net.h"
#include "resolve.h"
#include "seats.h"
#include "hero_say.h"
#include "prop_ask.h"

namespace ddc {
namespace {

constexpr ptrdiff_t kHeroUseItem       = 0x429750;  // DungeonController::HeroUseItem
constexpr ptrdiff_t kPanelUseItem      = 0x738480;  // the item grid's click: HeroUseItem(selected hero)
constexpr ptrdiff_t kSelectedHero      = 0x42AD80;  // the hero the raid UI has selected
constexpr ptrdiff_t kControllerUpdate  = 0x427640;  // DungeonController per-frame update
constexpr ptrdiff_t kRaid_Inventory    = 0x218;     // the party's Inventory::System
constexpr ptrdiff_t kInv_ItemsBegin    = 0x08;      // relative to an Inventory::System
constexpr ptrdiff_t kInv_ItemsEnd      = 0x10;
constexpr ptrdiff_t kItem_Stride       = 0x5A8;
constexpr ptrdiff_t kItem_Count        = 0x00;
constexpr ptrdiff_t kItem_Type         = 0x04;      // char[64]
constexpr ptrdiff_t kItem_Name         = 0x48;      // char[64]
constexpr ptrdiff_t kItem_Id           = 0x88;
constexpr ptrdiff_t kRaid_PartyBegin   = 0x08;
constexpr ptrdiff_t kItem_TypeHash     = 0x44;
constexpr ptrdiff_t kRaid_AreasBegin   = 0x740;     // Area* vector, map order
constexpr ptrdiff_t kRaid_AreasEnd     = 0x748;
constexpr ptrdiff_t kArea_Knowledge    = 0x110;     // the "knowledge" save key
constexpr ptrdiff_t kAreaSetKnowledge  = 0x5A0400;  // Area::SetKnowledge(Area*, uint const&)
constexpr ptrdiff_t kItemClear         = 0x5DE910;  // Item::Clear(item)
constexpr ptrdiff_t kInventorySettle   = 0x5E1830;  // recount + merge + notify
constexpr ptrdiff_t kRaid_PartyEnd     = 0x10;

// ADDING AN ITEM THE WAY THE ENGINE DOES (found 2026-09-13 through the
// InventoryAddItemEvent vtable, 0x140E68178, which only the add paths construct).
// FUN_1404255c0(ctrl, type, name) is the engine's own "give the party one of these":
//   Item(out, type, name, amount, -1, -1, 0, &empty vector, &zeroed 0x488 block)
//   Inventory add(inventory, &item, 1)       -- merges into stacks, fires the event
//   the vector's and the item's destructors
// Its constructor call was confirmed in the disassembly at 0x140425703..738.
constexpr ptrdiff_t kItemConstruct     = 0x5DD530;
constexpr ptrdiff_t kInventoryAdd      = 0x5DFB00;
constexpr ptrdiff_t kItemDestroy       = 0x3CE100;
constexpr ptrdiff_t kVectorDestroy     = 0x243C40;
// MOVING AN ITEM BETWEEN SLOTS THE WAY THE INVENTORY'S DRAG AND DROP DOES (2026-12-08).
// 0x5DF8F0 Inventory::SetItemAtSlotIndex(inventory, slot, Item* io): the slot takes *io
// and *io gets the slot's old item back; it keeps the filled-slot count (inventory+0x24)
// right and fires the inventory event. The drop handler 0x7ED600 calls it with a copy of
// the dragged item made by 0x3CDF60 (Item copy constructor, onto a zeroed 0x5A8 block).
// (Old build: FUN_1405d1610, same place before the add at +0x210.)
constexpr ptrdiff_t kInvSetSlot        = 0x5DF8F0;
constexpr ptrdiff_t kItemCopy          = 0x3CDF60;

using UseFn = uint64_t (*)(uintptr_t ctrl, uintptr_t hero, uintptr_t inv, uint32_t slot, int mode);
using UpdFn = void (*)(uintptr_t ctrl, float dt);
UseFn g_use_orig = nullptr;
UpdFn g_upd_orig = nullptr;

uintptr_t g_base = 0;
bool g_enabled = false;
uintptr_t g_ctrl = 0;
bool g_replaying = false;

constexpr int kQueue = 8;
ItemUseMsg g_queue[kQueue] = {};
int g_queued = 0;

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

// WHY FIREWOOD MAKES CAMP ON ONE MACHINE AND NOT THE OTHER.
//
// HeroUseItem only starts a campfire when FUN_140762EE0(RaidDisplay) says the
// party may camp; otherwise firewood falls through to the generic item path
// ("Item: Effect missing with name: firewood") and is simply spent. The host
// camped at 23:22 and the guest's replay of the same use did not. The check
// (decompiled 2026-09-12) wants all of:
//   area+0x1C == 0          the party stands in a room, not a corridor
//   display+0x40B0 == 2     the raid screen's mode
//   the tile type is not one of {1,2,6,10,11,12}
//   an entry of Raid+0x52C0 -> +0x2F0 with byte +0x10 == 0, or display+0x36DC == 2
//   some other room with +0x1C == 0 and state +0x110 == 3, or the debug flag
//   Raid+0x5118 == 0        not camping already
// Read-only: every field is read, and the engine's own check is called (it
// writes nothing), so the log says which condition the guest fails.
constexpr ptrdiff_t kGlobal_RaidDisplay = 0x118E570;
constexpr ptrdiff_t kCanCamp            = 0x771D90;
constexpr ptrdiff_t kDebugCampAnywhere  = 0x2A6ED34;

int LogCampCheck(const char* who) {
    const uintptr_t raid = Raid();
    uintptr_t disp = 0;
    Read(g_base + kGlobal_RaidDisplay, &disp, sizeof(disp));
    if (!raid || !disp) {
        Logf("camp check (%s): raid=%p display=%p -- nothing to read", who,
             reinterpret_cast<void*>(raid), reinterpret_cast<void*>(disp));
        return -1;
    }
    int camping = -1, mode = -1, alt = -1, area_kind = -1;
    uint8_t debug_flag = 0;
    uintptr_t area = 0;
    Read(raid + 0x5118, &camping, sizeof(camping));
    Read(disp + 0x40B0, &mode, sizeof(mode));
    Read(disp + 0x36DC, &alt, sizeof(alt));
    Read(g_base + kDebugCampAnywhere, &debug_flag, 1);
    if (Read(raid + 0x55D0, &area, sizeof(area)) && area) Read(area + 0x1C, &area_kind, 4);

    int open_entries = 0, entries = 0;
    uintptr_t holder = 0, lb = 0, le = 0;
    if (Read(raid + 0x52C0, &holder, 8) && holder && Read(holder + 0x2F0, &lb, 8) &&
        Read(holder + 0x2F8, &le, 8) && lb && le >= lb && (le - lb) / 8 < 64) {
        for (uintptr_t p = lb; p < le; p += 8) {
            uintptr_t e = 0;
            uint8_t used = 1;
            if (Read(p, &e, 8) && e && Read(e + 0x10, &used, 1)) {
                ++entries;
                if (used == 0) ++open_entries;
            }
        }
    }

    int rooms_state3 = 0, rooms = 0;
    uint32_t current_id = 0;
    uintptr_t rb = 0, re = 0;
    Read(raid + 0x758, &current_id, 4);
    if (Read(raid + 0x740, &rb, 8) && Read(raid + 0x748, &re, 8) && rb && re >= rb &&
        (re - rb) / 8 < 256) {
        for (uintptr_t p = rb; p < re; p += 8) {
            uintptr_t r = 0;
            int kind = -1, state = -1;
            uint32_t id = 0;
            if (!Read(p, &r, 8) || !r) continue;
            Read(r + 0x1C, &kind, 4);
            Read(r + 0x18, &id, 4);
            Read(r + 0x110, &state, 4);
            if (kind != 0) continue;
            ++rooms;
            if (id != current_id && state == 3) ++rooms_state3;
        }
    }

    int verdict = -1;
    __try {
        using CanCampFn = uint64_t (*)(uintptr_t);
        verdict = (reinterpret_cast<CanCampFn>(g_base + kCanCamp)(disp) & 0xFF) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        verdict = -2;
    }
    Logf("camp check (%s): engine says %s | in a room=%s (area kind %d) | screen mode %d "
         "(needs 2) | open entries %d of %d, alt %d (needs one open, or 2) | other rooms in "
         "state 3: %d of %d, debug flag %d (needs one, or the flag) | already camping %d "
         "(needs 0)",
         who, verdict == 1 ? "CAN CAMP" : verdict == 0 ? "cannot camp" : "check faulted",
         area_kind == 0 ? "yes" : "no", area_kind, mode, open_entries, entries, alt,
         rooms_state3, rooms, static_cast<int>(debug_flag), camping);
    return verdict;
}

uintptr_t ItemAt(uintptr_t inv, uint32_t slot) {
    uintptr_t b = 0, e = 0;
    if (!inv || !Read(inv + kInv_ItemsBegin, &b, 8) || !Read(inv + kInv_ItemsEnd, &e, 8) ||
        !b || e < b) return 0;
    const uintptr_t it = b + static_cast<size_t>(slot) * kItem_Stride;
    return it < e ? it : 0;
}

uintptr_t HeroByGuid(unsigned guid) {
    const uintptr_t raid = Raid();
    uintptr_t b = 0, e = 0;
    if (!raid || !Read(raid + kRaid_PartyBegin, &b, 8) || !Read(raid + kRaid_PartyEnd, &e, 8) ||
        !b || e < b) return 0;
    for (uintptr_t p = b; p < e; p += 8) {
        uintptr_t a = 0;
        if (Read(p, &a, 8) && a && ActorGuid(a) == guid) return a;
    }
    return 0;
}

// The hero whose turn is being decided on this machine, if it is this player's.
const ActorSlot* OwnHeroOnTurn() {
    if (!BattleIsLive() || CurrentTurnInput() != TurnInput::Local) return nullptr;
    const ControllerTable& t = BattleControllers();
    const ActorSlot* cur = t.count() > 0 ? t.Current(CurrentBattle()) : nullptr;
    return (cur && cur->is_hero && ActorSeat(*cur) == MyPlayer()) ? cur : nullptr;
}

// The hero whose turn it is in the fight, whoever commands it; 0 outside one.
uint32_t HeroTurnGuid() {
    if (!BattleIsLive()) return 0;
    const ControllerTable& t = BattleControllers();
    const ActorSlot* cur = t.count() > 0 ? t.Current(CurrentBattle()) : nullptr;
    return (cur && cur->is_hero) ? cur->guid : 0;
}

void CtrlUpdateDetour(uintptr_t ctrl, float dt) {
    if (ctrl && ctrl != g_ctrl) {
        g_ctrl = ctrl;
        Logf("item sync: dungeon controller is %p", reinterpret_cast<void*>(ctrl));
    }
    g_upd_orig(ctrl, dt);
}


// The seat of a party hero outside a fight (the Teams panel's own table); -1 if
// the hero is not in the party.
int HeroSeatOutsideFight(uint32_t guid) {
    UnitRow rows[12] = {};
    const int n = SeatUnitRows(rows, 12);
    for (int i = 0; i < n; ++i) {
        if (rows[i].is_hero && rows[i].wire_guid == guid) return rows[i].seat;
    }
    return -1;
}

bool HeroIsMine(uintptr_t hero) {
    return hero && HeroSeatOutsideFight(ActorGuid(hero)) == static_cast<int>(MyPlayer());
}

// Guest, outside a fight: ask the host to use the item (turn_guid 0 = a request).
// "Couldn't use dog treats: <why>." over the hero -- the item's id in words.
void SayItemRefused(uintptr_t hero, const char* item, const char* why) {
    if (!hero) return;
    char words[40] = {};
    for (size_t i = 0; item[i] && i + 1 < sizeof(words); ++i) words[i] = item[i] == '_' ? ' ' : item[i];
    char text[96] = {};
    sprintf_s(text, "Couldn't use %s: %s.", words, why);
    ActorSay(hero, "ddcoop_item_refused", text);
}

void AskHostToUse(uintptr_t hero, uintptr_t inv, uint32_t slot, int mode) {
    char who[48] = {};
    if (hero) ActorName(hero, who, sizeof(who));
    ItemUseMsg m{};
    const uintptr_t it = ItemAt(inv, slot);
    if (it) {
        Read(it + kItem_Type, m.type, sizeof(m.type) - 1);
        Read(it + kItem_Name, m.name, sizeof(m.name) - 1);
        Read(it + kItem_Id, &m.id, sizeof(m.id));
    }
    if (!it || !hero || !m.name[0]) return;
    if (!HeroIsMine(hero)) {
        Logf("item sync: %s is not one of your heroes -- its player (or the host) uses items "
             "on it", who[0] ? who : "that hero");
        SayItemRefused(hero, m.name, "I'm not your hero");
        return;
    }
    if (strcmp(m.name, "firewood") == 0) {
        Logf("item sync: the host decides when the party camps -- firewood is the host's to use");
        return;
    }
    static DWORD last = 0;
    if (GetTickCount() - last < 300) return;    // one click, one ask (a double click is not two)
    last = GetTickCount();
    m.guid = ActorGuid(hero);
    m.mode = mode;
    m.turn_guid = 0;
    SendItemUse(m);
    Logf("item sync: asked the host to use %s on %s -- every game uses it when the host does",
         m.name, who[0] ? who : "your hero");
}

// Host: guests' out-of-fight uses, done in the frame (not inside the network read).
struct ItemRequest { ItemUseMsg m; uint8_t from; };
ItemRequest g_requests[8] = {};
int g_requested = 0;

// Tell the player who asked (2026-12-29: the guest used to
// hear nothing and could only guess why the click did nothing).
void Refuse(const ItemRequest& q, uint8_t why) {
    ItemRefusedMsg r{};
    r.guid = q.m.guid;
    strncpy_s(r.name, q.m.name, _TRUNCATE);
    r.why = why;
    SendItemRefused(q.from, r);
}

void RunRequests() {
    if (CurrentRole() != Role::Host || g_requested == 0) return;
    if (CurrentGameState() != 8 || BattleIsLive()) {
        Logf("item sync: %d item use(s) a player asked for were dropped -- a fight started first",
             g_requested);
        for (int i = 0; i < g_requested; ++i) Refuse(g_requests[i], kItemRefusedFight);
        g_requested = 0;
        return;
    }
    // NOT WHILE SOMETHING IS OPEN ON THE HOST'S SCREEN (2026-12-30): with a curio's window up
    // the game puts any item used on the CURIO, so a guest's holy water for its own hero went
    // on the altar the host was looking at. The request waits until that is closed.
    if (!DungeonStandsStill()) return;
    static int test_refuse = -1;   // [diag] test_refuse_items=1 (host, tests only)
    if (test_refuse < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        test_refuse = static_cast<int>(DdcIniInt("diag", "test_refuse_items", 0, ini));
    }
    for (int i = 0; i < g_requested; ++i) {
        const ItemUseMsg& m = g_requests[i].m;
        const uint8_t from = g_requests[i].from;
        if (test_refuse == 1) {
            Logf("item sync: TEST -- refusing %s from %s as if the party had none left",
                 m.name, PlayerName(from));
            Refuse(g_requests[i], kItemRefusedNoneLeft);
            continue;
        }
        const uintptr_t hero = HeroByGuid(m.guid);
        const uintptr_t raid = Raid();
        const uintptr_t inv = raid ? raid + kRaid_Inventory : 0;
        if (!hero || !inv || !g_ctrl) {
            Refuse(g_requests[i], !hero ? kItemRefusedNotYours : kItemRefusedByGame);
            continue;
        }
        if (HeroSeatOutsideFight(m.guid) != from) {
            Logf("item sync: %s asked to use %s on a hero that is not theirs -- not used",
                 PlayerName(from), m.name);
            Refuse(g_requests[i], kItemRefusedNotYours);
            continue;
        }
        uintptr_t b = 0, e = 0;
        Read(inv + kInv_ItemsBegin, &b, 8);
        Read(inv + kInv_ItemsEnd, &e, 8);
        int slot = -1;
        for (uintptr_t it = b; b && it < e; it += kItem_Stride) {
            int32_t id = 0, count = 0;
            char type[16] = {};
            Read(it + kItem_Id, &id, sizeof(id));
            Read(it + kItem_Count, &count, sizeof(count));
            Read(it + kItem_Type, type, sizeof(type) - 1);
            if (id == m.id && count > 0 && strncmp(type, m.type, sizeof(type) - 1) == 0) {
                slot = static_cast<int>((it - b) / kItem_Stride);
                break;
            }
        }
        if (slot < 0) {
            Logf("item sync: %s asked to use %s, but the party has none left -- not used",
                 PlayerName(from), m.name);
            Refuse(g_requests[i], kItemRefusedNoneLeft);
            continue;
        }
        // Through the hooked entry, as the host's own click: UseDetour sends it to
        // every guest, the one that asked included.
        auto use = reinterpret_cast<UseFn>(g_base + kHeroUseItem);
        uint64_t r = 0;
        __try {
            r = use(g_ctrl, hero, inv, static_cast<uint32_t>(slot), m.mode);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            r = 0;
        }
        Logf("item sync: %s asked to use %s on their hero guid=%u -- %s", PlayerName(from),
             m.name, m.guid, (r & 0xFF) ? "used, on every game" : "the game refused it here too");
        if (!(r & 0xFF)) Refuse(g_requests[i], kItemRefusedByGame);
    }
    g_requested = 0;
}

void ItemRefusedHere(const ItemRefusedMsg& m) {
    const char* why = m.why == kItemRefusedFight     ? "a fight started first"
                      : m.why == kItemRefusedNotYours ? "I'm not your hero"
                      : m.why == kItemRefusedNoneLeft ? "we have none left"
                                                      : "it would do nothing now";
    Logf("item sync: the host did not use %s -- %s", m.name, why);
    SayItemRefused(HeroByGuid(m.guid), m.name, why);
}

uint64_t UseDetour(uintptr_t ctrl, uintptr_t hero, uintptr_t inv, uint32_t slot, int mode) {
    if (ctrl) g_ctrl = ctrl;

    // A GUEST USES THE PARTY'S ITEMS ONLY IN A FIGHT, ONLY ON ITS OWN HERO, ONLY ON
    // THAT HERO'S TURN (the players' rule, 2026-10-09). Everywhere else the items
    // are the host's to use: an item a guest used outside a fight changed HP and
    // supplies on that guest alone. The engine's callers ignore the result, so a
    // refusal is simply a click that does nothing.
    const uintptr_t party_inv = Raid() ? Raid() + kRaid_Inventory : 0;
    const bool guest_use = !g_replaying && CurrentRole() == Role::Guest && NetPeerConnected() &&
                           CurrentGameState() == 8 && party_inv && inv == party_inv;
    if (guest_use && !BattleIsLive()) {
        // OUTSIDE A FIGHT (2026-12-06 report: "the guest can't use Dog Treats; the host
        // has to control the Houndmaster"): the game allows Dog Treats, bandages and the
        // rest out of a fight, and only the host could. A guest's use is now ASKED OF
        // THE HOST and not done here: the host checks the hero is this player's, uses
        // it as its own use, and its item sync applies it on every game, this one
        // included -- one game decides, so the inventories and buffs cannot part.
        if (CurioTakesItem(ItemAt(inv, slot))) return 0;     // for the open curio, not the hero
        AskHostToUse(hero, inv, slot, mode);
        return 0;
    }
    if (guest_use) {
        const ActorSlot* own = OwnHeroOnTurn();
        if (!own || own->actor != hero) {
            static DWORD said = 0;
            if (GetTickCount() - said > 5000) {
                said = GetTickCount();
                Logf("item sync: not used -- in a fight a player uses items on their own "
                     "hero, on that hero's turn");
            }
            return 0;
        }
    }

    // What is being used, read BEFORE the call consumes it.
    ItemUseMsg m{};
    const uintptr_t it = ItemAt(inv, slot);
    if (it) {
        Read(it + kItem_Type, m.type, sizeof(m.type) - 1);
        Read(it + kItem_Name, m.name, sizeof(m.name) - 1);
        Read(it + kItem_Id, &m.id, sizeof(m.id));
    }
    if (strcmp(m.name, "firewood") == 0 && CurrentRole() != Role::None) {
        LogCampCheck(g_replaying ? "guest, replaying the host's firewood"
                                 : "this side, before using firewood");
    }
    const uint64_t r = g_use_orig(ctrl, hero, inv, slot, mode);

    if (g_replaying || !NetPeerConnected()) return r;
    if (guest_use && !(r & 0xFF)) {
        // The mod let it through and the GAME said no (2026-12-06 report: a guest
        // could not use Dog Treats) -- say which item and on whom.
        char who[48] = {};
        if (hero) ActorName(hero, who, sizeof(who));
        Logf("item sync: this player's %s on %s was not used -- the game itself refused it "
             "(mode %d)", m.name[0] ? m.name : "item", who[0] ? who : "this hero", mode);
    }
    if (!(r & 0xFF) || !it || !hero) return r;   // nothing was used
    if (CurrentRole() == Role::Host && !BattleIsLive() && CurioHasItem()) {
        // SPENT ON THE CURIO, NOT ON THE HERO (2026-12-30). This went out as a use on the
        // hero, and the guests' heroes drank the holy water: a buff only they had. The
        // curio's result reaches them by effect sync, the spent item with the supplies.
        Logf("item sync: %s went on the curio -- not a use on a hero", m.name);
        return r;
    }

    if (guest_use) {
        // To the host, which uses it on its own copy of the hero and passes it on
        // to the other guests. It goes out before this hero's action is decided,
        // so it arrives ahead of that action everywhere.
        m.guid = ActorGuid(hero);
        m.mode = mode;
        m.turn_guid = m.guid;
        SendItemUse(m);
        Logf("item sync: used %s on this player's hero guid=%u during a fight -- telling "
             "the host", m.name, m.guid);
        return r;
    }
    if (CurrentRole() != Role::Host) return r;

    const uintptr_t raid = Raid();
    if (inv != raid + kRaid_Inventory) {
        Logf("item sync: host used %s from an inventory other than the party's -- not "
             "sent", m.name);
        return r;
    }
    // IN A FIGHT TOO (2026-09-23). The use goes out now, before the hero's action
    // is decided, so on the same connection it always arrives ahead of that
    // action; the guest applies it when it takes the action (TakeRemoteSkill ->
    // ItemSyncApplyInFight), i.e. at the same point of the same turn. Dice are not
    // a concern: every action carries the host's RNG state and the guest adopts it.
    m.guid = ActorGuid(hero);
    m.mode = mode;
    m.turn_guid = HeroTurnGuid();
    SendItemUse(m);
    Logf("item sync: host used %s on hero guid=%u%s -- telling the guest", m.name, m.guid,
         BattleIsLive() ? " during a fight" : "");
    return r;
}

// The host's firewood, replayed here: does THIS game's campfire open by itself?
// Only when this game's own camp check passes and the replay runs. Every other end
// (no firewood here, check refused...) tells the camp code to start this side's
// campfire itself -- now, on that fact, instead of "1.5 s after the host's opened".
struct FirewoodOutcome {
    bool firewood = false;
    bool opens = false;
};

void ApplyOneInner(const ItemUseMsg& m, FirewoodOutcome& fw);

void ApplyOne(const ItemUseMsg& m) {
    FirewoodOutcome fw;
    fw.firewood = CurrentRole() == Role::Guest && strcmp(m.name, "firewood") == 0;
    ApplyOneInner(m, fw);
    if (fw.firewood && !fw.opens) CampFirewoodWillNotOpen();
}

void ApplyOneInner(const ItemUseMsg& m, FirewoodOutcome& fw) {
    const uintptr_t hero = HeroByGuid(m.guid);
    const uintptr_t raid = Raid();
    const uintptr_t inv = raid ? raid + kRaid_Inventory : 0;
    if (!hero || !inv || !g_ctrl) {
        Logf("item sync: cannot apply %s -- %s", m.name,
             !hero ? "no such hero here" : !g_ctrl ? "controller not seen yet" : "no raid");
        return;
    }
    // The same item, wherever it sits in THIS side's inventory: slots differ,
    // because loot is not synced.
    uintptr_t b = 0, e = 0;
    Read(inv + kInv_ItemsBegin, &b, 8);
    Read(inv + kInv_ItemsEnd, &e, 8);
    int slot = -1;
    for (uintptr_t it = b; b && it < e; it += kItem_Stride) {
        int32_t id = 0, count = 0;
        char type[16] = {};
        Read(it + kItem_Id, &id, sizeof(id));
        Read(it + kItem_Count, &count, sizeof(count));
        Read(it + kItem_Type, type, sizeof(type) - 1);
        if (id == m.id && count > 0 && strncmp(type, m.type, sizeof(type) - 1) == 0) {
            slot = static_cast<int>((it - b) / kItem_Stride);
            break;
        }
    }
    if (slot < 0) {
        Logf("item sync: the host used %s (id %d, type \"%s\") but this side has none -- its "
             "inventory has drifted (loot is not synced yet). This side holds:",
             m.name, m.id, m.type);
        for (uintptr_t it = b; b && it < e; it += kItem_Stride) {
            int32_t id = 0, count = 0;
            char type[16] = {}, name[32] = {};
            Read(it + kItem_Id, &id, sizeof(id));
            Read(it + kItem_Count, &count, sizeof(count));
            Read(it + kItem_Type, type, sizeof(type) - 1);
            Read(it + kItem_Name, name, sizeof(name) - 1);
            if (count > 0 || name[0]) {
                Logf("   slot %d: %s x%d (id %d, type \"%s\")",
                     static_cast<int>((it - b) / kItem_Stride), name, count, id, type);
            }
        }
        return;
    }
    // The replay calls the trampoline, not UseDetour, so the check is logged here.
    int camp_verdict = -1;
    if (strcmp(m.name, "firewood") == 0) camp_verdict = LogCampCheck("guest, replaying the host's firewood");
    g_replaying = true;
    uint64_t r = 0;
    __try {
        r = g_use_orig(g_ctrl, hero, inv, static_cast<uint32_t>(slot), m.mode);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("item sync: using %s raised an exception", m.name);
    }
    g_replaying = false;
    fw.opens = camp_verdict == 1 && (r & 0xFF);
    Logf("item sync: used %s on hero guid=%u to match %s (%s)", m.name, m.guid,
         CurrentRole() == Role::Host ? "the player who used it" : "the host",
         (r & 0xFF) ? "done" : "the engine REFUSED");
}

} // namespace

bool InstallItemSync(const Resolver& res, int enabled) {
    g_enabled = enabled != 0;
    if (!g_enabled) return false;
    g_base = res.module_base();
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) return false;
    void* use = reinterpret_cast<void*>(g_base + kHeroUseItem);
    void* upd = reinterpret_cast<void*>(g_base + kControllerUpdate);
    void* o1 = nullptr;
    void* o2 = nullptr;
    if (MH_CreateHook(use, reinterpret_cast<void*>(&UseDetour), &o1) != MH_OK ||
        MH_EnableHook(use) != MH_OK ||
        MH_CreateHook(upd, reinterpret_cast<void*>(&CtrlUpdateDetour), &o2) != MH_OK ||
        MH_EnableHook(upd) != MH_OK) {
        Logf("item sync: could not hook HeroUseItem / the controller update");
        return false;
    }
    g_use_orig = reinterpret_cast<UseFn>(o1);
    g_upd_orig = reinterpret_cast<UpdFn>(o2);
    Logf("item sync ON -- items the host uses on heroes, in and out of fights, are "
         "used on the guest too");
    return true;
}

void OnPeerItemUse(const ItemUseMsg& m) {
    if (CurrentRole() == Role::None || g_queued >= kQueue) return;
    // THE COUNT IS ALWAYS ONE. HeroUseItem's last argument is subtracted from the stack (decomp
    // 0x140423530: count -= param_5); the game's own clicks pass 1 (measured 2026-12-09, every item
    // test). A guest's other value would have added or removed any number of items on the host
    // (security review 2026-12-09).
    if (CurrentRole() == Role::Host && m.mode != 1) {
        Logf("item sync: %s sent an item use with count %d -- refused (the game uses one at a time)",
             PlayerName(NetCurrentPlayer()), m.mode);
        return;
    }
    if (CurrentRole() == Role::Host && m.turn_guid == 0 && !BattleIsLive()) {
        // A guest's request outside a fight (AskHostToUse): done in the next frame.
        if (g_requested < 8) {
            g_requests[g_requested].m = m;
            g_requests[g_requested].m.type[sizeof(m.type) - 1] = '\0';
            g_requests[g_requested].m.name[sizeof(m.name) - 1] = '\0';
            g_requests[g_requested].from = NetCurrentPlayer();
            ++g_requested;
        }
        return;
    }
    if (CurrentRole() == Role::Host) {
        // FROM A GUEST: only in a fight, and only for a hero that guest commands.
        const uint8_t from = NetCurrentPlayer();
        const ControllerTable& t = BattleControllers();
        const ActorSlot* s = (BattleIsLive() && t.count() > 0) ? t.ByGuid(m.guid) : nullptr;
        if (!s || !s->is_hero || from >= kMaxPlayers || ActorSeat(*s) != from) {
            Logf("item sync: %s used an item on hero guid=%u, which is not theirs to use "
                 "items on right now -- ignored", PlayerName(from), m.guid);
            return;
        }
        // The other guests see it too (the star goes through the host).
        uint8_t others = 0;
        for (uint8_t p = 1; p < kMaxPlayers; ++p) {
            if (p != from && PlayerPresent(p)) others |= static_cast<uint8_t>(1u << p);
        }
        if (others) {
            const uint8_t old = NetSetSendMask(others);
            SendItemUse(m);
            NetSetSendMask(old);
        }
        Logf("item sync: %s used %s on their hero guid=%u -- used here when that hero's "
             "turn is taken%s", PlayerName(from), m.name, m.guid,
             others ? ", and passed on to the other players" : "");
    }
    g_queue[g_queued] = m;
    g_queue[g_queued].type[sizeof(m.type) - 1] = '\0';
    g_queue[g_queued].name[sizeof(m.name) - 1] = '\0';
    ++g_queued;
}

// The guest's half of in-fight items: called from TakeRemoteSkill, i.e. while a
// host hero's turn is being selected here and before its action is handed out --
// the same point of the same turn the host used the item at. Outside a fight
// PollItemSync does this instead.
//
// ONLY THE ONES USED IN THIS HERO'S TURN. A machine that is a turn behind takes
// some other unit's decision first, and an item applied then would heal or cure a
// hero before an attack that, on the machine that used it, came before the item.
void ItemSyncApplyInFight(uint32_t actor_guid) {
    if (!g_enabled || g_queued == 0 || CurrentRole() == Role::None || !BattleIsLive()) return;
    int kept = 0;
    for (int i = 0; i < g_queued; ++i) {
        if (g_queue[i].turn_guid && g_queue[i].turn_guid != actor_guid) {
            g_queue[kept++] = g_queue[i];
            continue;
        }
        ApplyOne(g_queue[i]);
    }
    g_queued = kept;
}

// [diag] fight_item=<item name> (testing only, either side): once per fight, on
// this player's first hero turn, use one of that item on the acting hero through the same
// engine call the inventory panel makes (0x738480: HeroUseItem(controller,
// hero, Raid+0x218, slot, 1)) -- entered through the hooked address, so the
// send path above runs exactly as it does for a player's click.
bool ItemSyncTestUseInFight(uintptr_t hero) {
    static int read = 0;
    static int via_panel = 0;
    static char want[64] = {};
    static char only[48] = {};
    if (!read) {
        read = 1;
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        DdcIniStr("diag", "fight_item", "", want, sizeof(want), ini);
        if (want[0]) Logf("item sync: TEST -- this player will use one \"%s\" in each fight", want);
        via_panel = static_cast<int>(DdcIniInt("diag", "fight_item_panel", 0, ini));
        DdcIniStr("diag", "fight_item_hero", "", only, sizeof(only), ini);
        if (want[0] && via_panel) Logf("item sync: TEST -- through the inventory panel's own click routine");
    }
    if (!want[0] || !g_enabled || !hero || !g_ctrl || CurrentRole() == Role::None) return true;
    if (only[0]) {   // [diag] fight_item_hero=<name>: wait for that hero's turn
        char nm[48] = {};
        ActorName(hero, nm, sizeof(nm));
        if (_stricmp(nm, only) != 0) return false;
    }
    const uintptr_t raid = Raid();
    if (!raid) return true;
    const uintptr_t inv = raid + kRaid_Inventory;
    uintptr_t b = 0, e = 0;
    Read(inv + kInv_ItemsBegin, &b, 8);
    Read(inv + kInv_ItemsEnd, &e, 8);
    for (uintptr_t it = b; b && it < e; it += kItem_Stride) {
        int32_t count = 0;
        char name[64] = {};
        Read(it + kItem_Count, &count, sizeof(count));
        Read(it + kItem_Name, name, sizeof(name) - 1);
        if (count <= 0 || _stricmp(name, want) != 0) continue;
        const uint32_t slot = static_cast<uint32_t>((it - b) / kItem_Stride);
        if (via_panel) {
            // What a click in the item grid runs (0x738480): it asks the game which
            // hero is selected (0x42AD80) and uses the item on that one.
            const uintptr_t selected = reinterpret_cast<uintptr_t (*)()>(g_base + kSelectedHero)();
            Logf("item sync: TEST -- the game's selected hero is guid=%u (the acting hero guid=%u)",
                 selected ? ActorGuid(selected) : 0, ActorGuid(hero));
            const int32_t before = count;
            uint32_t s32 = slot;
            __try {
                reinterpret_cast<void (*)(uintptr_t, uint32_t*)>(g_base + kPanelUseItem)(0, &s32);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                Logf("item sync: TEST use of %s through the panel raised an exception", want);
                return true;
            }
            int32_t after = 0;
            Read(it + kItem_Count, &after, sizeof(after));
            Logf("item sync: TEST -- clicked %s (slot %u) in the fight: %d -> %d", want, slot,
                 before, after);
            return true;
        }
        auto use = reinterpret_cast<UseFn>(g_base + kHeroUseItem);
        uint64_t r = 0;
        __try {
            r = use(g_ctrl, hero, inv, slot, 1);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            Logf("item sync: TEST use of %s raised an exception", want);
            return true;
        }
        Logf("item sync: TEST -- used %s (slot %u) in the fight: %s", want, slot,
             (r & 0xFF) ? "done" : "the engine REFUSED (not usable now)");
        return true;
    }
    Logf("item sync: TEST -- no \"%s\" in the party inventory, which holds:", want);
    for (uintptr_t it = b; b && it < e; it += kItem_Stride) {
        int32_t count = 0;
        char name[64] = {}, type[16] = {};
        Read(it + kItem_Count, &count, sizeof(count));
        Read(it + kItem_Name, name, sizeof(name) - 1);
        Read(it + kItem_Type, type, sizeof(type) - 1);
        if (count > 0) Logf("   %s x%d (type \"%s\")", name, count, type);
    }
    return true;
}

// ---- room knowledge ------------------------------------------------------
AreaKnowledgeMsg g_knowledge_in{};
bool g_knowledge_pending = false;

bool ReadKnowledge(AreaKnowledgeMsg* out) {
    const uintptr_t raid = Raid();
    uintptr_t b = 0, e = 0;
    if (!raid || !Read(raid + kRaid_AreasBegin, &b, 8) || !Read(raid + kRaid_AreasEnd, &e, 8) ||
        !b || e < b) return false;
    const size_t n = (e - b) / 8;
    out->count = static_cast<uint16_t>(n < kMaxAreas ? n : kMaxAreas);
    for (int i = 0; i < out->count; ++i) {
        uintptr_t area = 0;
        uint32_t k = 0;
        if (Read(b + static_cast<uintptr_t>(i) * 8, &area, 8) && area) {
            Read(area + kArea_Knowledge, &k, 4);
        }
        out->knowledge[i] = static_cast<uint8_t>(k < 255 ? k : 255);
    }
    return true;
}

void ApplyKnowledge() {
    const uintptr_t raid = Raid();
    uintptr_t b = 0, e = 0;
    if (!raid || !Read(raid + kRaid_AreasBegin, &b, 8) || !Read(raid + kRaid_AreasEnd, &e, 8) ||
        !b || e < b) return;
    const int mine = static_cast<int>((e - b) / 8);
    if (mine != g_knowledge_in.count) {
        static int said = -1;
        if (said != mine) {
            said = mine;
            Logf("map: the host's raid has %d areas and this side's %d -- not copying what "
                 "the party knows", g_knowledge_in.count, mine);
        }
        return;
    }
    int raised = 0;
    for (int i = 0; i < mine; ++i) {
        uintptr_t area = 0;
        uint32_t k = 0;
        if (!Read(b + static_cast<uintptr_t>(i) * 8, &area, 8) || !area) continue;
        Read(area + kArea_Knowledge, &k, 4);
        const uint32_t want = g_knowledge_in.knowledge[i];
        if (want <= k) continue;
        __try {
            using SetKnowledgeFn = void (*)(uintptr_t, const uint32_t*);
            reinterpret_cast<SetKnowledgeFn>(g_base + kAreaSetKnowledge)(area, &want);
            ++raised;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            Logf("map: Area::SetKnowledge raised an exception for area %d", i);
            return;
        }
    }
    if (raised) Logf("map: learned %d area(s) the host's party already knows", raised);
}

// ---- party supplies ------------------------------------------------------
PartySuppliesMsg g_supplies_in{};
bool g_supplies_pending = false;

int ReadSupplies(PartySuppliesMsg* out) {
    const uintptr_t raid = Raid();
    const uintptr_t inv = raid ? raid + kRaid_Inventory : 0;
    uintptr_t b = 0, e = 0;
    out->count = 0;
    if (!inv || !Read(inv + kInv_ItemsBegin, &b, 8) || !Read(inv + kInv_ItemsEnd, &e, 8) ||
        !b || e < b || (e - b) / kItem_Stride > 64) return -1;
    for (uintptr_t it = b; it < e; it += kItem_Stride) {
        int32_t amount = 0, th = 0, id = 0;
        Read(it + kItem_Count, &amount, 4);
        Read(it + kItem_TypeHash, &th, 4);
        Read(it + kItem_Id, &id, 4);
        if (amount <= 0) continue;
        int k = 0;
        while (k < out->count && !(out->kinds[k].type_hash == th && out->kinds[k].id == id)) ++k;
        if (k == out->count) {
            if (out->count >= kMaxSupplyKinds) continue;
            out->kinds[k] = {th, id, 0};
            Read(it + kItem_Type, out->kinds[k].type, sizeof(out->kinds[k].type) - 1);
            Read(it + kItem_Name, out->kinds[k].name, sizeof(out->kinds[k].name) - 1);
            ++out->count;
        }
        out->kinds[k].amount += amount;
    }
    return out->count;
}

// One call of the engine's own item constructor and inventory add, as
// FUN_1404255c0 makes them (see kItemConstruct). Plain buffers only, so the
// structured exception guard is allowed here.
bool AddItemLikeEngine(uintptr_t inv, const char* type, const char* name, int32_t amount,
                       uint32_t* result) {
    using ConstructFn = uintptr_t (*)(uintptr_t item, const char* type, const char* name,
                                      int32_t amount, int32_t a, int32_t b, uint8_t flag,
                                      uintptr_t vec, uintptr_t block);
    using AddFn = uint32_t (*)(uintptr_t inv, uintptr_t item, uint8_t flag);
    using DestroyFn = void (*)(uintptr_t);
    const uintptr_t item = reinterpret_cast<uintptr_t>(calloc(1, kItem_Stride));
    const uintptr_t block = reinterpret_cast<uintptr_t>(calloc(1, 0x488));
    uint64_t vec[3] = {};
    bool ok = false;
    static bool said_inv = false;
    if (g_ctrl && !said_inv) {
        // The engine's own give-item adds to controller+0x320; this adds to Raid+0x218.
        said_inv = true;
        Logf("supplies: the dungeon controller's inventory %s the raid's party inventory",
             g_ctrl + 0x320 == inv ? "is" : "is NOT");
    }
    if (item && block) {
        __try {
            reinterpret_cast<ConstructFn>(g_base + kItemConstruct)(
                item, type, name, amount, -1, -1, 0, reinterpret_cast<uintptr_t>(vec), block);
            reinterpret_cast<DestroyFn>(g_base + kVectorDestroy)(reinterpret_cast<uintptr_t>(vec));
            *result = reinterpret_cast<AddFn>(g_base + kInventoryAdd)(inv, item, 1);
            reinterpret_cast<DestroyFn>(g_base + kItemDestroy)(item);
            ok = true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ok = false;
        }
    }
    free(reinterpret_cast<void*>(item));
    free(reinterpret_cast<void*>(block));
    return ok;
}

void ApplySupplies() {
    const uintptr_t raid = Raid();
    const uintptr_t inv = raid ? raid + kRaid_Inventory : 0;
    uintptr_t b = 0, e = 0;
    if (!inv || !Read(inv + kInv_ItemsBegin, &b, 8) || !Read(inv + kInv_ItemsEnd, &e, 8) ||
        !b || e < b || (e - b) / kItem_Stride > 64) return;
    PartySuppliesMsg mine{};
    if (ReadSupplies(&mine) < 0) return;
    bool cleared = false;
    for (int k = 0; k < mine.count; ++k) {
        const auto& have = mine.kinds[k];
        int32_t want = 0;
        for (int h = 0; h < g_supplies_in.count; ++h) {
            if (g_supplies_in.kinds[h].type_hash == have.type_hash &&
                g_supplies_in.kinds[h].id == have.id) { want = g_supplies_in.kinds[h].amount; break; }
        }
        if (have.amount <= want) continue;
        // Spend the surplus from the last stacks first, the way a stack runs down.
        int32_t surplus = have.amount - want;
        char name[32] = {};
        for (uintptr_t it = e; surplus > 0 && it > b;) {
            it -= kItem_Stride;
            int32_t amount = 0, th = 0, id = 0;
            Read(it + kItem_Count, &amount, 4);
            Read(it + kItem_TypeHash, &th, 4);
            Read(it + kItem_Id, &id, 4);
            if (amount <= 0 || th != have.type_hash || id != have.id) continue;
            if (!name[0]) Read(it + kItem_Name, name, sizeof(name) - 1);
            const int32_t take = surplus < amount ? surplus : amount;
            __try {
                if (take == amount) {
                    reinterpret_cast<void (*)(uintptr_t)>(g_base + kItemClear)(it);
                    cleared = true;
                } else {
                    *reinterpret_cast<int32_t*>(it + kItem_Count) = amount - take;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                Logf("supplies: could not spend %s", name);
                return;
            }
            surplus -= take;
        }
        Logf("supplies: %s %d -> %d to match the host", name[0] ? name : "item",
             have.amount, want);
    }
    // What the host has more of -- loot, curio rewards, anything picked up.
    for (int h = 0; h < g_supplies_in.count; ++h) {
        const auto& want = g_supplies_in.kinds[h];
        int32_t have = 0;
        for (int k = 0; k < mine.count; ++k) {
            if (mine.kinds[k].type_hash == want.type_hash && mine.kinds[k].id == want.id) {
                have = mine.kinds[k].amount;
                break;
            }
        }
        if (have >= want.amount) continue;
        char type[sizeof(want.type)] = {}, name[sizeof(want.name)] = {};
        memcpy(type, want.type, sizeof(type) - 1);
        memcpy(name, want.name, sizeof(name) - 1);
        const int32_t missing = want.amount - have;
        if (!type[0] || missing > 100000) continue;
        uint32_t result = 0;
        if (AddItemLikeEngine(inv, type, name, missing, &result)) {
            cleared = true;   // settle below, as after a removal
            Logf("supplies: %s %d -> %d to match the host (%s)", name[0] ? name : type, have,
                 want.amount, (result & 4) ? "the inventory is full -- some did not fit"
                                           : "added");
        } else {
            static int said_for = 0;
            if (said_for != (want.type_hash ^ want.id ^ want.amount)) {
                said_for = want.type_hash ^ want.id ^ want.amount;
                Logf("supplies: could not add %s (%s) to match the host", name, type);
            }
        }
    }
    if (cleared) {
        __try {
            reinterpret_cast<void (*)(uintptr_t)>(g_base + kInventorySettle)(inv);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            Logf("supplies: the inventory settle raised an exception");
        }
    }
}

// ---- party inventory layout ------------------------------------------------
PartyLayoutMsg g_layout_in{};
bool g_layout_have = false;
int g_layout_moves_logged = -1;

bool ReadLayout(PartyLayoutMsg* out) {
    const uintptr_t raid = Raid();
    const uintptr_t inv = raid ? raid + kRaid_Inventory : 0;
    uintptr_t b = 0, e = 0;
    *out = PartyLayoutMsg{};
    if (!inv || !Read(inv + kInv_ItemsBegin, &b, 8) || !Read(inv + kInv_ItemsEnd, &e, 8) ||
        !b || e < b || (e - b) / kItem_Stride > kMaxLayoutSlots) return false;
    out->count = static_cast<uint16_t>((e - b) / kItem_Stride);
    for (int i = 0; i < out->count; ++i) {
        const uintptr_t it = b + static_cast<size_t>(i) * kItem_Stride;
        int32_t amount = 0, th = 0, id = 0;
        Read(it + kItem_Count, &amount, 4);
        if (amount <= 0) continue;   // empty: all zero, whatever stale fields it keeps
        Read(it + kItem_TypeHash, &th, 4);
        Read(it + kItem_Id, &id, 4);
        out->slots[i] = {th, id, amount};
    }
    return true;
}

bool SameKind(const PartyLayoutMsg::Slot& a, const PartyLayoutMsg::Slot& b) {
    if (a.amount <= 0 || b.amount <= 0) return a.amount <= 0 && b.amount <= 0;
    return a.type_hash == b.type_hash && a.id == b.id;
}

// Put a copy of `src` (an item record of this inventory, or any valid Item) into slot i,
// as the drag and drop does; what slot i held comes back into the copy and is destroyed
// with it -- so the caller only ever passes a copy of something it keeps elsewhere.
bool PutCopyInSlot(uintptr_t inv, int i, uintptr_t src, int32_t amount_override) {
    using CopyFn = void (*)(uintptr_t dst, uintptr_t src);
    using SetFn = void (*)(uintptr_t inv, uint32_t slot, uintptr_t io);
    using DestroyFn = void (*)(uintptr_t);
    const uintptr_t tmp = reinterpret_cast<uintptr_t>(calloc(1, kItem_Stride));
    if (!tmp) return false;
    bool ok = false;
    __try {
        reinterpret_cast<CopyFn>(g_base + kItemCopy)(tmp, src);
        if (amount_override >= 0) *reinterpret_cast<int32_t*>(tmp + kItem_Count) = amount_override;
        reinterpret_cast<SetFn>(g_base + kInvSetSlot)(inv, static_cast<uint32_t>(i), tmp);
        reinterpret_cast<DestroyFn>(g_base + kItemDestroy)(tmp);
        ok = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    free(reinterpret_cast<void*>(tmp));
    return ok;
}

// Swap slots i and j: a copy of j goes into i (i's old item comes back into the copy),
// then that goes into j. Two engine calls, each keeping the filled-slot count.
bool SwapSlots(uintptr_t inv, int i, int j) {
    using CopyFn = void (*)(uintptr_t dst, uintptr_t src);
    using SetFn = void (*)(uintptr_t inv, uint32_t slot, uintptr_t io);
    using DestroyFn = void (*)(uintptr_t);
    uintptr_t b = 0;
    if (!Read(inv + kInv_ItemsBegin, &b, 8) || !b) return false;
    const uintptr_t tmp = reinterpret_cast<uintptr_t>(calloc(1, kItem_Stride));
    if (!tmp) return false;
    bool ok = false;
    __try {
        reinterpret_cast<CopyFn>(g_base + kItemCopy)(tmp, b + static_cast<size_t>(j) * kItem_Stride);
        reinterpret_cast<SetFn>(g_base + kInvSetSlot)(inv, static_cast<uint32_t>(i), tmp);
        reinterpret_cast<SetFn>(g_base + kInvSetSlot)(inv, static_cast<uint32_t>(j), tmp);
        reinterpret_cast<DestroyFn>(g_base + kItemDestroy)(tmp);
        ok = true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    free(reinterpret_cast<void*>(tmp));
    return ok;
}

// Guest: arrange this side's party inventory slot for slot like the host's. State
// based -- compares what is here with the host's last layout, whatever moved it (the
// host's drag, this player's drag, loot added in another order). Returns the moves.
int ApplyLayout() {
    const uintptr_t raid = Raid();
    const uintptr_t inv = raid ? raid + kRaid_Inventory : 0;
    PartyLayoutMsg mine{};
    if (!inv || !g_layout_have || !ReadLayout(&mine)) return -1;
    const PartyLayoutMsg& want = g_layout_in;
    if (mine.count != want.count) {
        static int said = 0;
        if (said != mine.count * 100 + want.count) {
            said = mine.count * 100 + want.count;
            Logf("inventory layout: this side has %d slots, the host %d -- not arranged",
                 mine.count, want.count);
        }
        return -1;
    }
    uintptr_t b = 0;
    Read(inv + kInv_ItemsBegin, &b, 8);
    auto rec = [&](int i) { return b + static_cast<size_t>(i) * kItem_Stride; };
    int moves = 0;
    // 1. the right KIND of item in every slot, by swaps first
    for (int i = 0; i < want.count; ++i) {
        if (SameKind(mine.slots[i], want.slots[i])) continue;
        int j = -1;
        for (int k = i + 1; k < want.count && j < 0; ++k)
            if (SameKind(mine.slots[k], want.slots[i]) && !SameKind(mine.slots[k], want.slots[k])) j = k;
        for (int k = i + 1; k < want.count && j < 0; ++k)
            if (SameKind(mine.slots[k], want.slots[i])) j = k;
        if (j >= 0) {
            if (!SwapSlots(inv, i, j)) { Logf("inventory layout: a slot swap FAULTED"); return -1; }
            std::swap(mine.slots[i], mine.slots[j]);
            ++moves;
            continue;
        }
        // Nothing of that kind left to swap in. Only one case is fixed here: this
        // slot is empty and this side holds the kind in fewer, bigger stacks than the
        // host -- split one (the copy takes the host's amount, the source gives it up),
        // so the totals never change. Anything else waits for the totals to settle.
        if (want.slots[i].amount <= 0 || mine.slots[i].amount > 0) continue;
        int src = -1;
        for (int k = 0; k < want.count && src < 0; ++k)
            if (k != i && SameKind(mine.slots[k], want.slots[i]) &&
                mine.slots[k].amount > want.slots[i].amount) src = k;
        if (src < 0 || !PutCopyInSlot(inv, i, rec(src), want.slots[i].amount)) continue;
        const int32_t left = mine.slots[src].amount - want.slots[i].amount;
        __try {
            *reinterpret_cast<int32_t*>(rec(src) + kItem_Count) = left;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return -1;
        }
        mine.slots[src].amount = left;
        mine.slots[i] = want.slots[i];
        ++moves;
    }
    for (int i = 0; i < want.count; ++i) {
        if (!SameKind(mine.slots[i], want.slots[i])) {
            if (moves > 0) Logf("inventory layout: %d move(s), slot %d still holds something else than the host's", moves, i + 1);
            return moves;   // amounts only once every slot holds the right kind
        }
    }
    // 2. the right AMOUNT in every slot (stacks split differently); the totals match
    // already, so this only moves counts between stacks of one kind.
    for (int i = 0; i < want.count; ++i) {
        if (want.slots[i].amount <= 0 || !SameKind(mine.slots[i], want.slots[i])) continue;
        int32_t now = 0;
        Read(rec(i) + kItem_Count, &now, 4);
        if (now == want.slots[i].amount || now <= 0) continue;
        __try {
            *reinterpret_cast<int32_t*>(rec(i) + kItem_Count) = want.slots[i].amount;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return -1;
        }
        ++moves;
    }
    if (moves > 0) {
        PartyLayoutMsg after{};
        ReadLayout(&after);
        const bool same = memcmp(after.slots, want.slots, sizeof(want.slots)) == 0;
        Logf("inventory layout: %d move(s) to arrange the party inventory like the host's -- %s",
             moves, same ? "matches the host's now" : "STILL DIFFERS");
    }
    return moves;
}

// [diag] test_inventory_shuffle=1 (testing only): once, a few seconds into the raid
// with no fight running, swap the first and the last filled party-inventory slots the
// way a drag would. On the host every guest must follow; on a guest it must snap back.
void TestInventoryShuffle() {
    static int on = -1;
    static int frames = 0;
    if (on < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        on = GetPrivateProfileIntA("diag", "test_inventory_shuffle", 0, ini);
        if (on > 0) Logf("inventory layout: TEST -- this player will move items in the party inventory");
    }
    if (on <= 0 || !NetPeerConnected() || CurrentGameState() != 8 || BattleIsLive()) { frames = 0; return; }
    if (++frames < 600) return;
    on = 0;
    const uintptr_t raid = Raid();
    const uintptr_t inv = raid ? raid + kRaid_Inventory : 0;
    PartyLayoutMsg l{};
    if (!inv || !ReadLayout(&l)) return;
    int first = -1, last = -1, empty = -1;
    for (int i = 0; i < l.count; ++i) {
        if (l.slots[i].amount > 0) { if (first < 0) first = i; last = i; }
        else if (empty < 0) empty = i;
    }
    // a different-kind pair if there is one, else into an empty slot
    int other = -1;
    for (int i = l.count - 1; i > first && other < 0; --i)
        if (l.slots[i].amount > 0 && !SameKind(l.slots[i], l.slots[first])) other = i;
    if (other < 0) other = empty >= 0 ? empty : last;
    if (first < 0 || other < 0 || other == first) { Logf("inventory layout: TEST -- nothing to move"); return; }
    const bool ok = SwapSlots(inv, first, other);
    Logf("inventory layout: TEST -- moved slot %d <-> slot %d (%s)", first + 1, other + 1,
         ok ? "done" : "FAULTED");
}

// The totals here equal the host's last ones, kind by kind in any order (the kinds are
// listed in slot order, so a moved item reorders the list without changing a total).
bool SuppliesMatchHost() {
    PartySuppliesMsg mine{};
    if (ReadSupplies(&mine) < 0 || mine.count != g_supplies_in.count) return false;
    for (int k = 0; k < mine.count; ++k) {
        bool found = false;
        for (int h = 0; h < g_supplies_in.count && !found; ++h)
            found = g_supplies_in.kinds[h].type_hash == mine.kinds[k].type_hash &&
                    g_supplies_in.kinds[h].id == mine.kinds[k].id &&
                    g_supplies_in.kinds[h].amount == mine.kinds[k].amount;
        if (!found) return false;
    }
    return true;
}

void PollMapAndSupplies() {
    const int state = CurrentGameState();
    if (state != 8 || BattleIsLive() || !NetPeerConnected()) return;   // in the raid, no fight
    if (CurrentRole() == Role::Host) {
        static DWORD last = 0;
        const DWORD now = GetTickCount();
        if (now - last < 1000) return;
        last = now;
        static AreaKnowledgeMsg sent_k{};
        AreaKnowledgeMsg k{};
        if (ReadKnowledge(&k) && memcmp(&k, &sent_k, sizeof(k)) != 0) {
            sent_k = k;
            SendAreaKnowledge(k);
        }
        static PartySuppliesMsg sent_s{};
        static DWORD sent_s_at = 0;
        PartySuppliesMsg s{};
        // On change, and every 10 s: a guest that joined or reloaded since has to get
        // the state too -- it is the state, not an event (2026-12-08: a third player
        // that loaded after the last change never received the totals at all).
        if (ReadSupplies(&s) >= 0 && (memcmp(&s, &sent_s, sizeof(s)) != 0 || now - sent_s_at > 10000)) {
            sent_s = s;
            sent_s_at = now;
            SendPartySupplies(s);
        }
        static PartyLayoutMsg sent_l{};
        static DWORD sent_l_at = 0;
        PartyLayoutMsg l{};
        // Sent on change, and again every 10 s so a guest that joined or loaded since
        // still gets it (the message is the state, not an event).
        if (ReadLayout(&l) && (memcmp(&l, &sent_l, sizeof(l)) != 0 || now - sent_l_at > 10000)) {
            sent_l = l;
            sent_l_at = now;
            SendPartyLayout(l);
        }
        return;
    }
    if (CurrentRole() == Role::Guest) {
        if (g_knowledge_pending) { g_knowledge_pending = false; ApplyKnowledge(); }
        if (g_supplies_pending) { g_supplies_pending = false; ApplySupplies(); }
        // The layout only once the totals agree, and never while this player holds the
        // mouse button (a drag in progress holds an item outside its slot).
        static DWORD last_l = 0;
        const DWORD now = GetTickCount();
        if (g_layout_have && now - last_l > 500 && !(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) {
            last_l = now;
            if (SuppliesMatchHost()) ApplyLayout();
        }
    }
}

// [diag] test_item_outside=<item name> (a guest, testing only): once, a few
// seconds into the raid with no fight running, try to use that item on the lead
// hero through the hooked entry -- the way a click on the inventory would. The
// expected result is the refusal in UseDetour.
void TestGuestUseOutsideFight() {
    static int read = 0;
    static char want[64] = {};
    static bool done = false;
    static int frames = 0;
    if (!read) {
        read = 1;
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        DdcIniStr("diag", "test_item_outside", "", want, sizeof(want), ini);
        if (want[0]) Logf("item sync: TEST -- this player will try to use \"%s\" outside a fight", want);
    }
    if (!want[0] || done || CurrentRole() == Role::None || !NetPeerConnected() || !g_ctrl) return;
    if (CurrentGameState() != 8 || BattleIsLive()) { frames = 0; return; }
    if (++frames < 300) return;
    done = true;
    const uintptr_t raid = Raid();
    const uintptr_t inv = raid ? raid + kRaid_Inventory : 0;
    uintptr_t pb = 0, hero = 0, b = 0, e = 0;
    if (!inv || !Read(raid + kRaid_PartyBegin, &pb, 8) || !pb || !Read(pb, &hero, 8) || !hero) return;
    {   // [diag] fight_item_hero=<name>: that hero instead of the lead
        char only[48] = {};
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        DdcIniStr("diag", "fight_item_hero", "", only, sizeof(only), ini);
        uintptr_t pe = 0;
        Read(raid + kRaid_PartyEnd, &pe, 8);
        for (uintptr_t p = pb; only[0] && p < pe; p += 8) {
            uintptr_t h = 0;
            char nm[48] = {};
            if (Read(p, &h, 8) && h) ActorName(h, nm, sizeof(nm));
            if (_stricmp(nm, only) == 0) { hero = h; break; }
        }
    }
    Read(inv + kInv_ItemsBegin, &b, 8);
    Read(inv + kInv_ItemsEnd, &e, 8);
    for (uintptr_t it = b; b && it < e; it += kItem_Stride) {
        int32_t count = 0;
        char name[64] = {};
        Read(it + kItem_Count, &count, sizeof(count));
        Read(it + kItem_Name, name, sizeof(name) - 1);
        if (count <= 0 || _stricmp(name, want) != 0) continue;
        auto use = reinterpret_cast<UseFn>(g_base + kHeroUseItem);
        uint64_t r = 0;
        __try {
            r = use(g_ctrl, hero, inv, static_cast<uint32_t>((it - b) / kItem_Stride), 1);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            Logf("item sync: TEST use of %s outside a fight raised an exception", want);
            return;
        }
        int32_t after = 0;
        Read(it + kItem_Count, &after, sizeof(after));
        char nm[48] = {};
        ActorName(hero, nm, sizeof(nm));
        Logf("item sync: TEST -- tried %s on %s outside a fight: %s (had %d, has %d)", want, nm,
             (r & 0xFF) ? "USED" : "not used", count, after);
        return;
    }
    Logf("item sync: TEST -- no \"%s\" in the party inventory to try outside a fight", want);
}

namespace {
int SlotOf(uint32_t type_hash, uint32_t id_hash) {
    const uintptr_t raid = Raid();
    uintptr_t b = 0, e = 0;
    if (!raid || !Read(raid + kRaid_Inventory + kInv_ItemsBegin, &b, 8) || !Read(raid + kRaid_Inventory + kInv_ItemsEnd, &e, 8)) return -1;
    for (uintptr_t it = b; b && it < e; it += kItem_Stride) {
        int32_t count = 0;
        uint32_t type = 0, id = 0;
        Read(it + kItem_Count, &count, 4);
        Read(it + kItem_TypeHash, &type, 4);
        Read(it + kItem_Id, &id, 4);
        if (count > 0 && type == type_hash && id == id_hash) return static_cast<int>((it - b) / kItem_Stride);
    }
    return -1;
}
} // namespace

bool PartyHasItem(uint32_t type_hash, uint32_t id_hash) { return SlotOf(type_hash, id_hash) >= 0; }

bool UseItemAsClicked(uintptr_t hero, uint32_t type_hash, uint32_t id_hash) {
    const int slot = SlotOf(type_hash, id_hash);
    if (slot < 0 || !g_ctrl || !hero) return false;
    return (reinterpret_cast<UseFn>(g_base + kHeroUseItem)(g_ctrl, hero, Raid() + kRaid_Inventory, static_cast<uint32_t>(slot), 1) & 0xFF) != 0;
}

void PollItemSync() {
    if (!g_enabled) return;
    TestGuestUseOutsideFight();
    TestInventoryShuffle();
    RunRequests();
    // THE USES BEFORE THE SUPPLIES (2026-12-06). A use is the cause, the supplies
    // count only its result: applied the other way round, a use that waited while
    // this game loaded found its item already taken away by the count, was never
    // used here, and its buff (Dog Treats) was missing on this game alone.
    if (g_queued > 0 && CurrentGameState() == 8 && !BattleIsLive()) {
        for (int i = 0; i < g_queued; ++i) ApplyOne(g_queue[i]);
        g_queued = 0;
    }
    PollMapAndSupplies();
}

void OnPeerAreaKnowledge(const AreaKnowledgeMsg& m) {
    if (CurrentRole() != Role::Guest) return;
    g_knowledge_in = m;
    g_knowledge_pending = true;
}

void OnPeerPartyLayout(const PartyLayoutMsg& m) {
    if (CurrentRole() != Role::Guest) return;
    g_layout_in = m;
    g_layout_have = true;
}

void OnPeerPartySupplies(const PartySuppliesMsg& m) {
    if (CurrentRole() != Role::Guest) return;
    g_supplies_in = m;
    // count indexes kinds[kMaxSupplyKinds] (security review 2026-12-09: unclamped, it read MBs past it)
    if (g_supplies_in.count > kMaxSupplyKinds) g_supplies_in.count = kMaxSupplyKinds;
    for (int i = 0; i < g_supplies_in.count; ++i) {
        g_supplies_in.kinds[i].type[sizeof(g_supplies_in.kinds[i].type) - 1] = 0;
        g_supplies_in.kinds[i].name[sizeof(g_supplies_in.kinds[i].name) - 1] = 0;
    }
    g_supplies_pending = true;
}

void OnPeerItemRefused(const ItemRefusedMsg& m) { ItemRefusedHere(m); }

} // namespace ddc
