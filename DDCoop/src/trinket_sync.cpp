#include "trinket_sync.h"

#include <windows.h>
#include <cstdio>
#include <cstring>

#include "mem.h"
#include "battle_probe.h"
#include "controller.h"
#include "dd_offsets.h"
#include "game_state.h"
#include "log.h"
#include "net.h"
#include "resolve.h"
#include "resolve_sync.h"

namespace ddc {
using namespace off;   // dd_offsets.h
namespace {

// Mental state. Recovered from the engine's own asserts, which name
// Actor::SetPendingAffliction / SetPendingVirtue and the fields they guard.
// The trinket type hash Hero::SwapTrinket matches Item+0x44 against.

using SwapFn = char (*)(uintptr_t hero, int old_id, int new_id);

// Taking a trinket OFF, the way the engine does it.
//
// SwapTrinket cannot do this: it looks the NEW id up in the trinket library
// before touching the inventory and returns 0 when it is missing, so id 0 --
// "no trinket" -- is refused at the door. That is what the old code tried, and
// what the log recorded as "the engine REFUSED".
//
// Inventory::System::RemoveItem takes the other road, and these three calls are
// it: empty the record in place, let the inventory recount and settle, then
// recompute the actor's buffs. Nothing here builds an engine object by hand --
// Item::Clear owns that work, including releasing the list the record holds.
// NOT 0x483B70: the leaked name table says that, this build calls 0x481A40.

using ItemClearFn  = void (*)(uintptr_t item);
using SettleFn     = void (*)(uintptr_t inventory);
using UpdateBuffFn = void (*)(uintptr_t actor);

uintptr_t g_base = 0;
bool g_enabled = false;
bool g_have_peer = false;
TrinketStateMsg g_peer{};
bool g_peer_dirty = false;
PartyStateMsg g_party{};
bool g_party_dirty = false;

int PartyActorsImpl(uintptr_t* out, int cap) {
    // The overlay's owner labels (seats.cpp) ask from the first frame drawn, which
    // can come before InstallTrinketSync: with no base yet this read the raw RVA
    // and the crash reporter logged two red "!!! EXCEPTION" lines at a guest's
    // start.
    if (!g_base) return 0;
    uintptr_t raid = 0;
    SafeCopy(g_base + off::kGlobal_Raid, &raid, sizeof(raid));
    uintptr_t b = 0, e = 0;
    if (!raid || !SafeCopy(raid + kRaid_PartyBegin, &b, 8) || !SafeCopy(raid + kRaid_PartyEnd, &e, 8) ||
        !b || e < b) return 0;
    int n = 0;
    for (uintptr_t p = b; p < e && n < cap; p += 8) {
        uintptr_t a = 0;
        if (SafeCopy(p, &a, 8) && a) out[n++] = a;
    }
    return n;
}

// One hero's equipped trinkets, as ids (and names, for the log).
int HeroTrinkets(uintptr_t hero, int32_t* ids, char (*names)[32], int cap) {
    uintptr_t b = 0, e = 0;
    if (!SafeCopy(hero + kHero_TrinketsBegin, &b, 8) || !SafeCopy(hero + kHero_TrinketsEnd, &e, 8) ||
        !b || e < b || (e - b) / kItem_Stride > 16) return 0;
    int n = 0;
    for (uintptr_t it = b; it < e && n < cap; it += kItem_Stride) {
        char type[16] = {};
        if (!SafeCopy(it + kItem_Type, type, sizeof(type) - 1)) continue;
        if (strcmp(type, "trinket") != 0) continue;
        int32_t id = 0;
        if (!SafeCopy(it + kItem_Id, &id, sizeof(id)) || id == 0) continue;
        ids[n] = id;
        if (names) {
            names[n][0] = '\0';
            SafeCopy(it + kItem_Name, names[n], sizeof(names[n]) - 1);
            names[n][sizeof(names[n]) - 1] = '\0';
        }
        ++n;
    }
    return n;
}

void Build(TrinketStateMsg* m) {
    *m = TrinketStateMsg{};
    uintptr_t heroes[kTrinketHeroes] = {};
    const int n = PartyActorsImpl(heroes, kTrinketHeroes);
    for (int i = 0; i < n; ++i) {
        auto& h = m->heroes[m->count];
        h.guid = ActorGuid(heroes[i]);
        h.n = static_cast<uint8_t>(HeroTrinkets(heroes[i], h.ids, h.names, kTrinketSlots));
        ++m->count;
    }
}

uint32_t Signature(const TrinketStateMsg& m) {
    uint32_t s = 2166136261u;
    for (int i = 0; i < m.count; ++i) {
        s = (s ^ m.heroes[i].guid) * 16777619u;
        for (int k = 0; k < m.heroes[i].n; ++k) s = (s ^ static_cast<uint32_t>(m.heroes[i].ids[k])) * 16777619u;
    }
    return s;
}

// Guest: make each hero's trinkets match the host's. A trinket only here is
// swapped for one only there; the engine does the swap and the buff refresh.
void Apply() {
    uintptr_t heroes[kTrinketHeroes] = {};
    const int n = PartyActorsImpl(heroes, kTrinketHeroes);
    const auto swap = reinterpret_cast<SwapFn>(g_base + kSwapTrinket);
    for (int i = 0; i < n; ++i) {
        const unsigned guid = ActorGuid(heroes[i]);
        const TrinketStateMsg::Hero* want = nullptr;
        for (int k = 0; k < g_peer.count; ++k) {
            if (g_peer.heroes[k].guid == guid) { want = &g_peer.heroes[k]; break; }
        }
        if (!want) continue;

        int32_t mine[kTrinketSlots] = {};
        char mine_names[kTrinketSlots][32] = {};
        const int have = HeroTrinkets(heroes[i], mine, mine_names, kTrinketSlots);

        // Multiset difference both ways.
        int32_t extra[kTrinketSlots] = {}, missing[kTrinketSlots] = {};
        int ne = 0, nm = 0;
        bool used[kTrinketSlots] = {};
        for (int a = 0; a < have; ++a) {
            bool found = false;
            for (int b = 0; b < want->n; ++b) {
                if (!used[b] && want->ids[b] == mine[a]) { used[b] = true; found = true; break; }
            }
            if (!found) extra[ne++] = mine[a];
        }
        for (int b = 0; b < want->n; ++b) if (!used[b]) missing[nm++] = want->ids[b];

        const int pairs = ne < nm ? ne : nm;
        for (int p = 0; p < pairs; ++p) {
            char ok = 0;
            __try {
                ok = swap(heroes[i], extra[p], missing[p]);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                ok = 0;
            }
            const char* to = "?";
            for (int b = 0; b < want->n; ++b) if (want->ids[b] == missing[p]) to = want->names[b];
            Logf("trinkets: hero guid=%u -- swapped a trinket for the host's %s (%s)", guid,
                 to, ok ? "done" : "the engine REFUSED");
        }
        // MORE ON THE HOST: fill empty slots. An empty slot is still a record;
        // marked as "a trinket with id 0" (the trinket type hash at +0x44, id 0
        // at +0x88) it is exactly what SwapTrinket looks for, so the engine's own
        // swap builds the new trinket into it and refreshes the buffs.
        int filled = 0;
        if (nm > ne) {
            int32_t type_hash = 0;
            SafeCopy(g_base + kGlobal_TrinketTypeHash, &type_hash, sizeof(type_hash));
            uintptr_t b = 0, e = 0;
            SafeCopy(heroes[i] + kHero_TrinketsBegin, &b, 8);
            SafeCopy(heroes[i] + kHero_TrinketsEnd, &e, 8);
            for (int p = pairs; p < nm && type_hash && b && e > b; ++p) {
                uintptr_t empty = 0;
                for (uintptr_t it = b; it < e; it += kItem_Stride) {
                    char type[16] = {};
                    int32_t id = 0;
                    SafeCopy(it + kItem_Type, type, sizeof(type) - 1);
                    SafeCopy(it + kItem_Id, &id, sizeof(id));
                    if (strcmp(type, "trinket") != 0 || id == 0) { empty = it; break; }
                }
                if (!empty) break;
                char ok = 0;
                __try {
                    *reinterpret_cast<volatile int32_t*>(empty + kItem_TypeHash) = type_hash;
                    *reinterpret_cast<volatile int32_t*>(empty + kItem_Id) = 0;
                    ok = swap(heroes[i], 0, missing[p]);
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    ok = 0;
                }
                const char* to = "?";
                for (int b2 = 0; b2 < want->n; ++b2) if (want->ids[b2] == missing[p]) to = want->names[b2];
                Logf("trinkets: hero guid=%u -- equipped the host's %s into an empty slot (%s)",
                     guid, to, ok ? "done" : "the engine REFUSED");
                if (ok) ++filled;
            }
        }
        // FEWER ON THE HOST: take the surplus off. The mirror of filling an
        // empty slot, and through the same door -- SwapTrinket is how the engine
        // makes every trinket change, and id 0 is how "no trinket" is written
        // (see the empty-slot fill above). Deliberately NOT done by clearing the
        // item record by hand: the engine also refreshes the buffs a trinket
        // grants, and a record cleared behind its back would leave those applied.
        for (int p = pairs; p < ne; ++p) {
            const char* from = "?";
            for (int a = 0; a < have; ++a) {
                if (mine[a] == extra[p]) { from = mine_names[a]; break; }
            }
            // Find the record by the same two fields the engine matches on.
            int32_t type_hash = 0;
            SafeCopy(g_base + kGlobal_TrinketTypeHash, &type_hash, sizeof(type_hash));
            uintptr_t b = 0, e = 0, slot = 0;
            SafeCopy(heroes[i] + kHero_TrinketsBegin, &b, 8);
            SafeCopy(heroes[i] + kHero_TrinketsEnd, &e, 8);
            for (uintptr_t it = b; type_hash && b && e > b && it < e; it += kItem_Stride) {
                int32_t amount = 0, th = 0, id = 0;
                SafeCopy(it + kItem_Amount, &amount, sizeof(amount));
                SafeCopy(it + kItem_TypeHash, &th, sizeof(th));
                SafeCopy(it + kItem_Id, &id, sizeof(id));
                if (amount > 0 && th == type_hash && id == extra[p]) { slot = it; break; }
            }
            if (!slot) {
                Logf("trinkets: hero guid=%u -- cannot take off %s: no inventory slot holds it",
                     guid, from);
                continue;
            }
            bool ok = false;
            __try {
                reinterpret_cast<ItemClearFn>(g_base + kItemClear)(slot);
                reinterpret_cast<SettleFn>(g_base + kInventorySettle)(heroes[i] + kHero_Inventory);
                reinterpret_cast<UpdateBuffFn>(g_base + kUpdateTrinketBuffs)(heroes[i]);
                ok = true;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                ok = false;
            }
            Logf("trinkets: hero guid=%u -- took off %s, which the host no longer has (%s)",
                 guid, from, ok ? "done" : "FAULTED");
        }
    }
}

void BuildParty(PartyStateMsg* m) {
    *m = PartyStateMsg{};
    uintptr_t heroes[4] = {};
    const int n = PartyActorsImpl(heroes, 4);
    for (int i = 0; i < n; ++i) {
        auto& h = m->heroes[m->count++];
        h.guid = ActorGuid(heroes[i]);
        SafeCopy(heroes[i] + off::kActor_CurrentHp, &h.hp, sizeof(float));
        SafeCopy(heroes[i] + kHero_Stress, &h.stress, sizeof(float));
        {
            unsigned rm = 0;
            SafeCopy(heroes[i] + off::kActor_RankMask, &rm, sizeof(rm));
            h.rank_mask = static_cast<uint16_t>(rm);
        }
        SafeCopy(heroes[i] + kHero_Trait, &h.trait, sizeof(int32_t));
        SafeCopy(heroes[i] + kHero_Affliction, &h.affliction, sizeof(int32_t));
        SafeCopy(heroes[i] + kHero_Virtue, &h.virtue, sizeof(int32_t));
        SafeCopy(heroes[i] + kHero_PendingAffliction, &h.pending_affliction, sizeof(int32_t));
        SafeCopy(heroes[i] + kHero_PendingVirtue, &h.pending_virtue, sizeof(int32_t));
    }
}

// One line per hero and affliction/virtue, not one per party message (2026-11-13:
// remembering only the last hero repeated four lines every ten seconds).
// kind 0 = handed over as pending, kind 1 = this game made it current,
// kind 2 = Death's Door on one side only (id 1 = the host's hero, 2 = this game's).
struct MindNote { unsigned guid; int32_t id; };
MindNote g_mind_notes[3][8] = {};
// A hero at Death's Door here or on the host but not both, outside a fight.
bool g_deaths_door_reload_owed = false;
// A hero's new state needs the host's save; asked for once the host's reveals are done.
bool g_mind_reload_owed = false;

bool MindNoteSeen(int kind, unsigned guid, int32_t id) {
    for (const MindNote& n : g_mind_notes[kind]) {
        if (n.guid == guid && n.id == id) return true;
    }
    return false;
}

// True the first time (guid, id) is noted for this kind.
bool MindNoteOnce(int kind, unsigned guid, int32_t id) {
    MindNote* free_slot = nullptr;
    for (MindNote& n : g_mind_notes[kind]) {
        if (n.guid == guid) {
            if (n.id == id) return false;
            n.id = id;               // same hero, a new state
            return true;
        }
        if (!n.guid && !free_slot) free_slot = &n;
    }
    if (!free_slot) free_slot = &g_mind_notes[kind][0];
    free_slot->guid = guid;
    free_slot->id = id;
    return true;
}

void ApplyParty() {
    uintptr_t heroes[4] = {};
    const int n = PartyActorsImpl(heroes, 4);

    // PARTY ORDER, checked before anything else.
    //
    // A hero moved outside battle reorders the party. With different orders every turn belongs to a
    // different hero on each screen, and HP corrections go to whoever now stands there.
    //
    // The guest cannot simply shuffle its own party: reordering outside battle is a UI action with
    // rules, and writing ranks by hand would leave the engine's own idea of the order untouched.
    // What it CAN do is notice, say so plainly, and ask for the campaign again, as FIX DESYNC does.
    // NO CLOCK. Messages arrive in the order they were sent, so this report comes after every move
    // the host made before it: the one moment the orders may honestly differ is a move that has
    // ARRIVED and is not applied yet. Then the comparison waits for it (g_party_dirty stays set).
    // One reload per disagreement; the same disagreement after it is said once, with what to do,
    // rather than reloading in a loop.
    {
        static bool asked = false;
        static bool told = false;
        if (HallwayMovesPending()) {
            g_party_dirty = true;            // compare once the move is in
            return;
        }
        bool disagrees = false;
        for (int k = 0; k < g_party.count && k < 4 && !disagrees; ++k) {
            const auto& w = g_party.heroes[k];
            if (!w.rank_mask) continue;
            for (int i = 0; i < n; ++i) {
                if (ActorGuid(heroes[i]) != w.guid) continue;
                unsigned mine = 0;
                SafeCopy(heroes[i] + off::kActor_RankMask, &mine, sizeof(mine));
                if (mine && mine != w.rank_mask) disagrees = true;
                break;
            }
        }
        if (!disagrees) {
            asked = false;
            told = false;
        } else if (!asked) {
            asked = true;
            Logf("party order: this side has the heroes in a different order from the "
                 "host -- reloading the host's campaign to get back in step");
            SendResyncRequest(ResyncReason::PartyOrder);
        } else if (!told) {
            told = true;
            Logf("party order: the heroes are still in a different order from the host's "
                 "after reloading -- press FIX DESYNC in the co-op panel");
        }
    }
    for (int i = 0; i < n; ++i) {
        const unsigned guid = ActorGuid(heroes[i]);
        for (int k = 0; k < g_party.count && k < 4; ++k) {
            const auto& w = g_party.heroes[k];
            if (w.guid != guid) continue;
            float hp = 0.0f, st = 0.0f;
            SafeCopy(heroes[i] + off::kActor_CurrentHp, &hp, sizeof(hp));
            SafeCopy(heroes[i] + kHero_Stress, &st, sizeof(st));
            // 0 HP OUTSIDE A FIGHT IS DEATH'S DOOR, NOT DEATH (2026-12-06, full Cove run):
            // a trap took the host's Reynauld to 0 HP and +10 stress, and this used to
            // stop here for any hero at 0 -- so the guests kept him at 1 HP AND missed the
            // stress, and the next fight split on its first decision. Death's Door is
            // more than a number (it carries its own debuffs, and the next hit can kill),
            // so HP 0 is never written: the host's save is loaded, as for an affliction.
            // Stress and mental state are still matched below.
            const bool door_here = hp <= 0.0f, door_there = w.hp <= 0.0f;
            if (door_here != door_there && !BattleIsLive()) {
                if (MindNoteOnce(2, guid, door_there ? 1 : 2)) {
                    Logf("party: hero guid=%u is at Death's Door %s -- this game will load the "
                         "host's save so both games agree", guid,
                         door_there ? "on the host but not here" : "here but not on the host");
                    g_deaths_door_reload_owed = true;
                }
            } else if (!door_here && !door_there) {
                MindNoteOnce(2, guid, 0);   // healthy again: a later Death's Door counts anew
            }
            if (door_here || door_there) {
                // In a fight the snapshots own HP; out of one, the reload above does.
                __try {
                    if (st != w.stress) *reinterpret_cast<volatile float*>(heroes[i] + kHero_Stress) = w.stress;
                } __except (EXCEPTION_EXECUTE_HANDLER) {}
                if (st - w.stress >= 1.0f || w.stress - st >= 1.0f) {
                    Logf("party: hero guid=%u stress %.0f -> %.0f to match the host", guid, st, w.stress);
                }
                break;
            }
            // Mental state, adopted whole. These are plain ints the engine
            // writes itself when its resolve check fires; the guest never runs
            // that check, so without this its hero sits at 100 stress with no
            // affliction while the host's is afflicted.
            int32_t mine[5] = {};
            SafeCopy(heroes[i] + kHero_Trait, &mine[0], sizeof(int32_t));
            SafeCopy(heroes[i] + kHero_Affliction, &mine[1], sizeof(int32_t));
            SafeCopy(heroes[i] + kHero_Virtue, &mine[2], sizeof(int32_t));
            SafeCopy(heroes[i] + kHero_PendingAffliction, &mine[3], sizeof(int32_t));
            SafeCopy(heroes[i] + kHero_PendingVirtue, &mine[4], sizeof(int32_t));
            const int32_t want[5] = {w.trait, w.affliction, w.virtue,
                                     w.pending_affliction, w.pending_virtue};
            // A VIRTUE OR AFFLICTION THIS GAME DID NOT ROLL. Out of a fight the host alone rolls it
            // -- a curio, an obstacle dug through, a corridor step. It is put through this game's
            // own check (BreakAsOnHost), which shows it and adds its buffs. Until this game has
            // shown it the ids differ (current there, pending here): that is not a difference, and
            // copying them would give the id without the buffs and split the next fight's initiative.
            // Only if the engine did not take it: copy the ids and load the host's save.
            const int32_t host_aff = w.affliction ? w.affliction : w.pending_affliction;
            const int32_t host_vir = w.virtue ? w.virtue : w.pending_virtue;
            const bool host_broke = host_aff != 0 || host_vir != 0;
            const bool same_here = (mine[1] ? mine[1] : mine[3]) == host_aff &&
                                   (mine[2] ? mine[2] : mine[4]) == host_vir;
            const bool shown_here = mine[1] != 0 || mine[2] != 0;
            bool own_reveal = host_broke && same_here && (shown_here || BreakIsQueued(heroes[i]));
            if (!host_broke) {
                MindNoteOnce(0, guid, 0);       // calm: a later break counts anew
            } else if (!own_reveal && !shown_here && !BattleIsLive() && CurrentGameState() == 8 &&
                       MindNoteOnce(0, guid, host_aff ? host_aff : host_vir)) {
                own_reveal = BreakAsOnHost(heroes[i], host_aff, host_vir, w.trait);
                if (own_reveal) {
                    Logf("party: hero guid=%u broke down on the host, outside a fight -- the same "
                         "%s here", guid, host_aff ? "affliction" : "virtue");
                    st = 100.0f;
                } else {
                    Logf("party: hero guid=%u became %s on the host, outside a fight, and this game "
                         "could not follow -- it will load the host's save", guid,
                         host_aff ? "afflicted" : "virtuous");
                    g_mind_reload_owed = true;
                }
            }
            const ptrdiff_t at[5] = {kHero_Trait, kHero_Affliction, kHero_Virtue,
                                     kHero_PendingAffliction, kHero_PendingVirtue};
            bool mind_changed = false;
            __try {
                if (hp != w.hp) *reinterpret_cast<volatile float*>(heroes[i] + off::kActor_CurrentHp) = w.hp;
                if (st != w.stress) *reinterpret_cast<volatile float*>(heroes[i] + kHero_Stress) = w.stress;
                for (int f = 0; f < 5 && !own_reveal; ++f) {
                    if (mine[f] == want[f]) continue;
                    *reinterpret_cast<volatile int32_t*>(heroes[i] + at[f]) = want[f];
                    mind_changed = true;
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            if (mind_changed) {
                Logf("party: hero guid=%u mental state now matches the host "
                     "(affliction %d -> %d, virtue %d -> %d, pending %d/%d, trait %d)",
                     guid, mine[1], want[1], mine[2], want[2], want[3], want[4], want[0]);
            }
            if (hp - w.hp >= 1.0f || w.hp - hp >= 1.0f || st - w.stress >= 1.0f || w.stress - st >= 1.0f) {
                Logf("party: hero guid=%u HP %.0f -> %.0f, stress %.0f -> %.0f to match the host",
                     guid, hp, w.hp, st, w.stress);
            }
            break;
        }
    }

    // ONE RELOAD, AFTER THE HOST'S LAST REVEAL. The host shows a party's new
    // afflictions and virtues one hero at a time, seconds apart (four of them after
    // one dug-through obstacle); asking at the first would load a save the later
    // ones are not in yet, and four times. Asked once no hero on the host still has
    // one pending, and not in a fight (the resolve sync covers fights).
    if (g_deaths_door_reload_owed && !BattleIsLive()) {
        g_deaths_door_reload_owed = false;
        SendResyncRequest(ResyncReason::DeathsDoor);
    }
    if (g_mind_reload_owed && !BattleIsLive()) {
        bool host_pending = false;
        for (int k = 0; k < g_party.count && k < 4; ++k) {
            const auto& w = g_party.heroes[k];
            if (w.pending_affliction || w.pending_virtue) host_pending = true;
        }
        if (!host_pending) {
            g_mind_reload_owed = false;
            Logf("party: the host has shown every new affliction and virtue -- loading its "
                 "save now");
            SendResyncRequest(ResyncReason::MindState);
        }
    }
}

} // namespace

bool InstallTrinketSync(const Resolver& res, int enabled) {
    g_enabled = enabled != 0;
    g_base = res.module_base();
    if (g_enabled) {
        Logf("trinket sync ON -- the host reports each hero's trinkets; the guest "
             "swaps any that differ with Hero::SwapTrinket");
    }
    return g_enabled;
}

void OnPeerTrinketState(const TrinketStateMsg& m) {
    if (CurrentRole() != Role::Guest) return;
    g_peer = m;
    if (g_peer.count > kTrinketHeroes) g_peer.count = kTrinketHeroes;
    for (int i = 0; i < g_peer.count; ++i) {
        if (g_peer.heroes[i].n > kTrinketSlots) g_peer.heroes[i].n = kTrinketSlots;
        for (int k = 0; k < kTrinketSlots; ++k) g_peer.heroes[i].names[k][31] = '\0';
    }
    g_have_peer = true;
    g_peer_dirty = true;
}

void OnPeerPartyState(const PartyStateMsg& m) {
    if (CurrentRole() != Role::Guest) return;
    g_party = m;
    if (g_party.count > 4) g_party.count = 4;
    g_party_dirty = true;
}

int RaidPartyActors(uintptr_t* out, int cap) { return PartyActorsImpl(out, cap); }

void SendPartyNow() {
    if (!g_enabled || CurrentRole() != Role::Host || !NetPeerConnected()) return;
    PartyStateMsg p{};
    BuildParty(&p);
    if (p.count) SendPartyState(p);
}

void ApplyPartyBeforeFight() {
    if (!g_enabled || !g_party_dirty || CurrentRole() != Role::Guest || BattleIsLive()) return;
    g_party_dirty = false;
    ApplyParty();
}

void PollTrinketSync() {
    if (!g_enabled || !NetPeerConnected()) return;
    // Outside fights only: trinket buffs changing mid-battle would change the
    // battle, and the battle itself is kept in step by other means.
    // THE HAMLET COUNTS TOO. This ran only in the dungeon (state 8), which is
    // the one place trinkets are NOT equipped -- so a trinket put on in town
    // never reached the guest at all, and the two parties fought with different
    // modifiers. Town visit states (18/19) are included now; battles still are
    // not, because the per-decision snapshot owns what happens inside a fight.
    const int state_now = CurrentGameState();
    const bool in_dungeon = (state_now == 8);
    const bool in_town = (state_now == 18 || state_now == 19);
    if ((!in_dungeon && !in_town) || BattleIsLive()) return;

    if (CurrentRole() == Role::Host) {
        static uint32_t last_sig = 0;
        static DWORD last_check = 0;
        static DWORD last_send = 0;
        const DWORD now = GetTickCount();
        if (now - last_check < 500) return;
        last_check = now;
        // HP and stress: on a change of at least a point, or every 10 s.
        {
            static uint32_t last_party = 0;
            static DWORD last_party_send = 0;
            PartyStateMsg p{};
            BuildParty(&p);
            uint32_t sig = 2166136261u;
            for (int i = 0; i < p.count; ++i) {
                sig = (sig ^ p.heroes[i].guid) * 16777619u;
                sig = (sig ^ static_cast<uint32_t>(p.heroes[i].hp)) * 16777619u;
                sig = (sig ^ static_cast<uint32_t>(p.heroes[i].stress)) * 16777619u;
                sig = (sig ^ static_cast<uint32_t>(p.heroes[i].affliction)) * 16777619u;
                sig = (sig ^ static_cast<uint32_t>(p.heroes[i].virtue)) * 16777619u;
                sig = (sig ^ static_cast<uint32_t>(p.heroes[i].pending_affliction)) * 16777619u;
                sig = (sig ^ static_cast<uint32_t>(p.heroes[i].pending_virtue)) * 16777619u;
                sig = (sig ^ static_cast<uint32_t>(p.heroes[i].trait)) * 16777619u;
                sig = (sig ^ p.heroes[i].rank_mask) * 16777619u;   // a reorder is news too
            }
            if (p.count && (sig != last_party || now - last_party_send > 10000)) {
                last_party = sig;
                last_party_send = now;
                SendPartyState(p);
            }
        }
        TrinketStateMsg m{};
        Build(&m);
        if (m.count == 0) return;
        const uint32_t sig = Signature(m);
        // On change, and every 10 s so a guest that was loading still gets it.
        if (sig != last_sig || now - last_send > 10000) {
            if (sig != last_sig) {
                Logf("trinkets: host party trinkets changed -- telling the guest");
            }
            last_sig = sig;
            last_send = now;
            SendTrinketState(m);
        }
        return;
    }

    if (CurrentRole() == Role::Guest && g_party_dirty) {
        g_party_dirty = false;
        ApplyParty();
    }
    if (CurrentRole() == Role::Guest && g_have_peer && g_peer_dirty) {
        g_peer_dirty = false;
        Apply();
    }
}

} // namespace ddc
