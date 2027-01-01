#include "guid_map.h"

#include <cstring>

#include <windows.h>

#include "mem.h"
#include "battle_probe.h"
#include "controller.h"
#include "dd_offsets.h"
#include "ini_gate.h"
#include "log.h"
#include "net.h"
#include "sync_barrier.h"
#include "turn_dice_sync.h"

namespace ddc {
namespace {

struct Pair {
    uint32_t local = 0;
    uint32_t wire = 0;
};

// More than one line-up's worth: a pair is kept for the whole fight, and a
// Necromancer raises a new Bone Soldier (a new guid) every few turns.
constexpr int kMaxPairs = 64;
Pair g_pairs[kMaxPairs] = {};
int g_pair_count = 0;

// The host's last published line-up, kept so the guest can pair against it the
// moment its own table appears -- the two arrive in either order.
GuidMapMsg g_from_host = {};
bool g_have_host = false;
unsigned g_host_after = 0;   // how many turn starts of the host had come before that line-up
int g_refused = 0;           // slots the last comparison could not pair

// The local line-up, kept for the same reason.
struct LocalSlot {
    int32_t index = -1;
    uint32_t guid = 0;
    uint32_t name_hash = 0;
    char name[48] = {};
};
LocalSlot g_local[kMaxMapActors] = {};
int g_local_count = 0;

// Our monsters held only in the party vector (kPartyIndexBase).
LocalSlot g_party[kMaxMapActors] = {};
int g_party_count = 0;

uint32_t g_last_sent_sig = 0;

// THE SAME FIGHT, OR ANOTHER ONE? The host only tells a guest that a fight starts on a tile; each
// game rolls the creatures itself, from its own data -- so two games that disagree on what can
// spawn (another set of mods is the usual way) start different fights.
//
// Checked once per fight, guest only, from the two line-ups this file already keeps. ONE WAY ONLY:
// a creature this game has that the host's line-up does not hold at all. The host's list may be
// longer -- it keeps a dead unit's place until the round ends (see Rebuild), a summon may sit in
// its party entries -- so "the host has more" proves nothing; "this game has one the host has not"
// cannot happen in the same fight. Then this game asks for the host's save, as FIX DESYNC does.
// Twice in a row, the save did not cure it (the cause is outside the fight: mods, files): asking
// again would only loop, so it is said instead.
bool g_lineup_checked = false;
int g_lineup_asked_in_a_row = 0;
uintptr_t g_lineup_battle = 0;   // the fight checked: a reloaded fight is a new one

void CheckLineup() {
    if (CurrentRole() != Role::Guest || !BattleIsLive()) return;
    const uintptr_t battle = CurrentBattle();
    if (battle != g_lineup_battle) {
        g_lineup_battle = battle;
        g_lineup_checked = false;
    }
    if (g_lineup_checked) return;
    if (!g_have_host || g_local_count == 0) return;
    int host_table = 0;
    while (host_table < g_from_host.count && host_table < kMaxMapActors &&
           g_from_host.e[host_table].index < kPartyIndexBase) {
        ++host_table;
    }
    // The host's line-up of this fight not complete yet (or ours ahead of it): the
    // next update decides.
    if (host_table < g_local_count) return;
    g_lineup_checked = true;

    char extra[160] = {};
    int missing = 0;
    for (int i = 0; i < g_local_count; ++i) {
        const uint32_t h = g_local[i].name_hash;
        int here = 0, there = 0;
        for (int k = 0; k < g_local_count; ++k) here += g_local[k].name_hash == h;
        for (int k = 0; k < g_from_host.count && k < kMaxMapActors; ++k) {
            there += g_from_host.e[k].name_hash == h;
        }
        if (here <= there) continue;
        bool said = false;                       // name each creature once
        for (int k = 0; k < i && !said; ++k) said = g_local[k].name_hash == h;
        if (said) continue;
        ++missing;
        if (strlen(extra) + strlen(g_local[i].name) + 3 < sizeof(extra)) {
            if (extra[0]) strcat_s(extra, ", ");
            strcat_s(extra, g_local[i].name);
        }
    }
    if (!missing) {
        g_lineup_asked_in_a_row = 0;
        Logf("fight: this fight began with the same monsters as the host's (%d unit(s) checked)",
             g_local_count);
        return;
    }
    if (g_lineup_asked_in_a_row >= 1) {
        Logf("fight: this fight again began with other monsters than the host's (%s here) "
             "although this game loaded the host's save for the last one -- not asking a "
             "second time. The two games most likely differ in their mods: the host and "
             "every guest need exactly the same mods enabled. FIX DESYNC in the panel "
             "loads the host's fight now.", extra);
        return;
    }
    ++g_lineup_asked_in_a_row;
    Logf("fight: this fight began with other monsters than the host's (%s here, which the "
         "host's fight does not have) -- loading the host's fight, as FIX DESYNC does", extra);
    SendResyncRequest(ResyncReason::Lineup);
}

// WHAT A PAIRING COMPARES: THE CREATURE'S CLASS, NOT ITS NAME (2026-11-12, a
// player's report: FIX DESYNC after every fight). The display name is in the
// player's language: the host's French "Brigand coupe-gorge" and the guest's
// English "Brigand Cutthroat" are one creature, but their name hashes differ,
// so every monster of every fight was refused, the guid map stayed empty, and
// the first decision found "guid 10 on the host, 12 here" -- a desync, a
// reload, and the reloaded fight (names from the host's save) paired at once.
// The class ("brigand_cutthroat_A") is the engine's identifier and the same in
// every language. Heroes keep their names: a player named them, the save holds
// the name, and the class walk is only proven on monsters.
uint32_t IdentityHash(uintptr_t actor, bool is_hero, const char* name) {
    if (!is_hero && actor) {
        char cls[64] = {};
        ActorClassName(actor, cls, sizeof(cls));
        if (cls[0]) return GuidMapNameHash(cls);
    }
    return GuidMapNameHash(name);
}

// The LIVING monsters in Battle+0x38 that the table does not hold: summons
// raised this round. Index = kPartyIndexBase + their order among those. Not the
// place in the vector: the host's keeps the dead, a guest that loaded the fight
// mid-way has none, and a dead Bone Soldier's place would then name the guest's
// living one (same name, so the name check would not catch it). The dead need
// nothing new: their pairs are kept for the whole fight. Pass an empty table to
// hold nothing back.
int ReadPartyExtras(const ControllerTable& t, LocalSlot* out, int max) {
    const uintptr_t battle = CurrentBattle();
    if (!battle || !BattleIsLive()) return 0;
    uintptr_t begin = 0, end = 0;
    if (!SafeRead(battle + off::kBattle_MonsterPartyBegin, &begin)) return 0;
    if (!SafeRead(battle + off::kBattle_MonsterPartyEnd, &end)) return 0;
    if (!begin || end <= begin || (end - begin) > 0x400) return 0;
    int n = 0;
    const int entries = static_cast<int>((end - begin) / 8);
    for (int k = 0; k < entries && n < max; ++k) {
        uintptr_t a = 0;
        if (!SafeRead(begin + static_cast<uintptr_t>(k) * 8, &a) || !a) continue;
        const uint32_t guid = ActorGuid(a);
        if (!guid || t.ByGuid(guid)) continue;
        float hp = 0.0f;
        if (!SafeRead(a + off::kActor_CurrentHp, &hp) || !(hp > 0.0f)) continue;
        LocalSlot& ls = out[n];
        ls.index = kPartyIndexBase + n;
        ++n;
        ls.guid = guid;
        ActorName(a, ls.name, sizeof(ls.name));
        ls.name_hash = IdentityHash(a, false, ls.name);
    }
    return n;
}

// Pair the host's party-only monsters with ours by place and name. Only ever
// ADDS a pair, and only where neither number is paired yet; a refusal leaves the
// guid unpaired, which fails loudly (see Rebuild).
bool PairParty() {
    if (!g_have_host) return false;
    bool added = false;
    for (int k = 0; k < g_from_host.count && k < kMaxMapActors; ++k) {
        const GuidMapMsg::Entry& he = g_from_host.e[k];
        if (he.index < kPartyIndexBase) continue;
        for (int i = 0; i < g_party_count; ++i) {
            const LocalSlot& ls = g_party[i];
            if (ls.index != he.index) continue;
            if (ls.name_hash != he.name_hash || g_pair_count >= kMaxPairs) break;
            bool taken = false;
            for (int q = 0; q < g_pair_count && !taken; ++q) {
                taken = g_pairs[q].local == ls.guid || g_pairs[q].wire == he.guid;
            }
            if (taken) break;
            g_pairs[g_pair_count].local = ls.guid;
            g_pairs[g_pair_count].wire = he.guid;
            ++g_pair_count;
            added = true;
            Logf("guid map: paired %s, raised this round (local guid %u is the host's guid %u)",
                 ls.name, ls.guid, he.guid);
            break;
        }
    }
    return added;
}

uint32_t Signature(const ControllerTable& t, const LocalSlot* extra, int nextra) {
    uint32_t s = 2166136261u;
    for (int i = 0; i < t.count(); ++i) {
        const ActorSlot& c = t.slots()[i];
        s = (s ^ static_cast<uint32_t>(c.index)) * 16777619u;
        s = (s ^ c.guid) * 16777619u;
    }
    for (int i = 0; i < nextra; ++i) {
        s = (s ^ static_cast<uint32_t>(extra[i].index)) * 16777619u;
        s = (s ^ extra[i].guid) * 16777619u;
    }
    return s;
}

// Pair local slots with the host's by actor-array index, and only where the
// names agree.
//
// A refused pair is left untranslated on purpose. Sending a guid the far side
// does not know produces a loud "unmatched" at the receiver; quietly substituting
// a neighbour produces a battle where the two machines hit different creatures
// and neither logs anything. The first is a bug report, the second is this
// project's worst failure mode.
bool Rebuild() {
    if (!g_have_host || g_local_count == 0) return false;

    // Build the new pairing aside and COMMIT IT ONLY WHEN IT IS COMPLETE.
    //
    // The host publishes a new line-up the moment its table changes, and that
    // usually reaches us BEFORE our own table has been rebuilt -- so the first
    // comparison is the host's new line-up against our old one, every name
    // disagrees, and the first version threw the working pairs away. Actions in
    // that window arrived untranslatable: nine "unmatched" in one session. The
    // previous pairing stays in force until a whole new one exists; a mismatch
    // is only reported if it survives our own rebuild (the next call here).
    Pair next[kMaxPairs] = {};
    int count = 0;
    int refused = 0;

    // TWINS KEEP THEIR PAIR (2026-11-12, a player's report). Two Courtiers of the
    // same class were paired right for a whole fight, then one round the two games
    // held them in each other's actor-array slots, the slot-by-slot pairing below
    // swapped them ("local guid 118 is the host's 119" and back), and every hit on
    // one landed on the other. A guid never changes in a fight, so a pair that
    // still names a creature of the same class on both sides is still true: keep
    // it, and pair only the rest by slot.
    bool host_used[kMaxMapActors] = {};
    bool local_kept[kMaxMapActors] = {};
    for (int i = 0; i < g_local_count && count < kMaxMapActors; ++i) {
        const LocalSlot& ls = g_local[i];
        uint32_t wire = 0;
        for (int q = 0; q < g_pair_count && !wire; ++q) {
            if (g_pairs[q].local == ls.guid) wire = g_pairs[q].wire;
        }
        if (!wire) continue;
        for (int k = 0; k < g_from_host.count && k < kMaxMapActors; ++k) {
            const GuidMapMsg::Entry& he = g_from_host.e[k];
            if (he.guid != wire || he.index >= kPartyIndexBase || host_used[k]) continue;
            if (he.name_hash != ls.name_hash) break;
            host_used[k] = true;
            local_kept[i] = true;
            next[count].local = ls.guid;
            next[count].wire = wire;
            ++count;
            break;
        }
    }

    for (int i = 0; i < g_local_count && count < kMaxMapActors; ++i) {
        if (local_kept[i]) continue;
        const LocalSlot& ls = g_local[i];
        int pick = -1;
        // By slot, as before.
        for (int k = 0; k < g_from_host.count && k < kMaxMapActors; ++k) {
            const GuidMapMsg::Entry& he = g_from_host.e[k];
            if (he.index != ls.index) continue;
            if (he.name_hash == ls.name_hash && !host_used[k]) pick = k;
            break;
        }
        // Its slot holds another class, or a kept twin: the ONE unpaired host
        // creature of the same class, if there is exactly one.
        if (pick < 0) {
            int n_same = 0;
            for (int k = 0; k < g_from_host.count && k < kMaxMapActors; ++k) {
                const GuidMapMsg::Entry& he = g_from_host.e[k];
                if (he.index >= kPartyIndexBase || host_used[k] ||
                    he.name_hash != ls.name_hash) continue;
                ++n_same;
                pick = k;
            }
            if (n_same != 1) pick = -1;
        }
        if (pick < 0) { ++refused; continue; }
        host_used[pick] = true;
        next[count].local = ls.guid;
        next[count].wire = g_from_host.e[pick].guid;
        ++count;
    }

    // A FIGHT LOADED AFTER A DEATH HAS NO PLACE FOR THE DEAD. The host's game
    // keeps a dead unit's place in the round's order until the round ends; a game
    // that loaded the fight from the host's save has no such place, so every unit
    // after it sits one slot lower here and the slot-by-slot pairing above refuses
    // them all ("4 slot(s) still disagree", 2026-10-10) -- until the next round,
    // and a Monsters player who arrives meanwhile cannot tell which monsters are
    // theirs. Both lists hold only the living, in the order they act: when they
    // are the same length and name the same creatures in the same order, pair
    // them in that order.
    // The host's actor-array entries only; its party entries come after them.
    int host_table = 0;
    while (host_table < g_from_host.count && host_table < kMaxMapActors &&
           g_from_host.e[host_table].index < kPartyIndexBase) {
        ++host_table;
    }
    bool by_order = false;
    if (refused && host_table == g_local_count) {
        int hi[kMaxMapActors] = {};
        int li[kMaxMapActors] = {};
        const int n = g_local_count;
        for (int i = 0; i < n; ++i) { hi[i] = i; li[i] = i; }
        for (int i = 1; i < n; ++i) {
            for (int k = i; k > 0 && g_from_host.e[hi[k]].index < g_from_host.e[hi[k - 1]].index; --k) {
                const int t = hi[k]; hi[k] = hi[k - 1]; hi[k - 1] = t;
            }
            for (int k = i; k > 0 && g_local[li[k]].index < g_local[li[k - 1]].index; --k) {
                const int t = li[k]; li[k] = li[k - 1]; li[k - 1] = t;
            }
        }
        bool same = true;
        for (int i = 0; i < n && same; ++i) {
            same = g_from_host.e[hi[i]].name_hash == g_local[li[i]].name_hash;
        }
        if (same) {
            count = 0;
            for (int i = 0; i < n; ++i) {
                next[count].local = g_local[li[i]].guid;
                next[count].wire = g_from_host.e[hi[i]].guid;
                ++count;
            }
            refused = 0;
            by_order = true;
        }
    }

    // Not a difference yet: the host is ahead of this game, and sends more than one line-up while
    // a creature dies. GuidMapCheckAtTurnStart compares the two at the same moment.
    g_refused = refused;
    if (refused) return false;

    // A PAIRING IS FOR THE WHOLE FIGHT. A creature's guid never
    // changes, so a pair stays true after it dies -- and the host's snapshot for
    // the action that killed it still lists it. Dropping the dead Madman's pair
    // (local 418 = host 416) let the host's "416" fall through untranslated onto
    // the guest's OWN 416, the Pelagic Guardian: the desync check set the
    // Guardian's HP to the dying Madman's 2, then back to 25 a turn later.
    // Carry forward every earlier pair the new line-up does not mention.
    for (int i = 0; i < g_pair_count && count < kMaxPairs; ++i) {
        bool known = false;
        for (int k = 0; k < count && !known; ++k) {
            known = next[k].local == g_pairs[i].local || next[k].wire == g_pairs[i].wire;
        }
        if (!known) next[count++] = g_pairs[i];
    }

    bool changed = (count != g_pair_count);
    for (int i = 0; i < count && !changed; ++i) {
        changed = next[i].local != g_pairs[i].local || next[i].wire != g_pairs[i].wire;
    }
    for (int i = 0; i < count; ++i) g_pairs[i] = next[i];
    g_pair_count = count;
    if (!changed) return false;   // same pairing as before: nothing to report

    int renumbered = 0;
    for (int i = 0; i < g_pair_count; ++i) {
        if (g_pairs[i].local != g_pairs[i].wire) ++renumbered;
    }
    Logf("guid map: paired all %d actor(s) with the host by %s; "
         "%d numbered differently here", g_pair_count,
         by_order ? "their order in the round (the host's game still keeps a place for a "
                    "unit that died, this loaded fight does not)"
                  : "actor-array slot",
         renumbered);
    for (int i = 0; i < g_pair_count; ++i) {
        if (g_pairs[i].local == g_pairs[i].wire) continue;
        Logf("   local guid %u is the host's guid %u", g_pairs[i].local,
             g_pairs[i].wire);
    }
    return true;
}

} // namespace

uint32_t GuidMapNameHash(const char* name) {
    uint32_t h = 2166136261u;
    if (!name) return h;
    for (const char* c = name; *c; ++c) {
        h = (h ^ static_cast<unsigned char>(*c)) * 16777619u;
    }
    return h;
}

// Is every unit of this table still one the engine's battle holds? The table is
// rebuilt only when a turn moves on, but it is read every poll -- and as a fight
// ends the engine frees its actors first. Publishing then asked a freed Foreman for
// its class through its virtual table (12-07 Farmstead, host, caught at
// dbghelp+0x145A4 in ActorClassName as the battle closed). A caught fault is the
// lucky case: a recycled vtable jumps into whatever is there now. A stale table
// is simply not read; the next rebuild brings a live one.
bool TableStillLive(const ControllerTable& t) {
    const uintptr_t battle = CurrentBattle();
    if (!battle) return false;
    for (int i = 0; i < t.count(); ++i) {
        const ActorSlot& c = t.slots()[i];
        if (c.actor && !ActorStillInBattle(battle, c.actor)) return false;
    }
    return true;
}

void GuidMapObserveLocal(const ControllerTable& t) {
    if (!TableStillLive(t)) return;
    g_local_count = 0;
    for (int i = 0; i < t.count() && g_local_count < kMaxMapActors; ++i) {
        const ActorSlot& c = t.slots()[i];
        if (!c.guid) continue;
        LocalSlot& ls = g_local[g_local_count++];
        ls.index = static_cast<int32_t>(c.index);
        ls.guid = c.guid;
        ls.name_hash = IdentityHash(c.actor, c.is_hero, c.name);
        strncpy_s(ls.name, c.name[0] ? c.name : "?", _TRUNCATE);
    }
    // WHO COMMANDS EACH UNIT IS READ THROUGH THE PAIRING (seats.cpp WireGuid), and
    // this table was just built with the old one. A Farmstead wave's reinforcements:
    // the Monsters player's table, built before the new monsters
    // were paired, gave it two Farmhands that were not its own and left its
    // Foreman to the host -- each waited on the other. So a changed pairing
    // builds the table again (that build finds the pairing unchanged).
    static bool rebuilding = false;
    if (CurrentRole() != Role::Guest) return;
    g_party_count = ReadPartyExtras(t, g_party, kMaxMapActors);
    CheckLineup();
    const bool rebuilt = Rebuild();
    const bool raised = PairParty();
    if ((rebuilt || raised) && !rebuilding && BattleIsLive()) {
        rebuilding = true;
        RebuildBattleControllers();
        rebuilding = false;
    }
}

void GuidMapSendIfHost(const ControllerTable& t) {
    if (CurrentRole() != Role::Host || !NetPeerConnected()) return;
    if (!TableStillLive(t)) return;

    // Only when the line-up actually changes. The table is rebuilt several times a turn, and
    // republishing an unchanged map every time would put more traffic on the wire than the
    // decisions do.
    //
    // ...AND TO EVERY PLAYER WHO ARRIVES IN A FIGHT ALREADY UNDER WAY. With no pairs its game
    // cannot tell whose a monster is (seats.cpp WireGuid answers "unknown"), takes every monster
    // for the host's, and waits for the host -- who is waiting for that player. So: once per new
    // connection (a fresh game keeps the map until its own table exists), and once more when a hold
    // for a loading player ends -- a game that reloaded in place threw its map away with the fight
    // it left.
    static unsigned seen_connects = 0;
    static bool was_holding = false;
    const bool holding = BarrierHolding();
    bool arrival = NetConnectCount() != seen_connects || (was_holding && !holding);
    seen_connects = NetConnectCount();
    was_holding = holding;

    LocalSlot extra[kMaxMapActors] = {};
    const int nextra = ReadPartyExtras(t, extra, kMaxMapActors);
    const uint32_t sig = Signature(t, extra, nextra);
    if (sig == g_last_sent_sig && !arrival) return;
    const bool again = sig == g_last_sent_sig;
    g_last_sent_sig = sig;

    GuidMapMsg m{};
    for (int i = 0; i < t.count() && m.count < kMaxMapActors; ++i) {
        const ActorSlot& c = t.slots()[i];
        if (!c.guid) continue;
        GuidMapMsg::Entry& e = m.e[m.count++];
        e.index = static_cast<int32_t>(c.index);
        e.guid = c.guid;
        e.name_hash = IdentityHash(c.actor, c.is_hero, c.name);
    }
    int raised = 0;
    for (int i = 0; i < nextra && m.count < kMaxMapActors; ++i) {
        GuidMapMsg::Entry& e = m.e[m.count++];
        e.index = extra[i].index;
        e.guid = extra[i].guid;
        e.name_hash = extra[i].name_hash;
        ++raised;
    }
    if (!m.count) return;
    SendGuidMap(m);
    if (again) {
        Logf("guid map: published %d actor(s) again -- a player has just arrived in "
             "this fight and needs them", m.count);
    } else {
        Logf("guid map: published %d actor(s) to the guests, so they can translate "
             "their own numbering into mine", m.count);
    }
    if (raised) {
        Logf("   %d of them only in the monster party (raised this round, or dead)", raised);
    }
}

// Guest, at a turn's start: `turn_start` numbers the host's own start of this turn among all that
// came. A line-up the host sent before it is one this game must have by now; a later one is not
// compared, its creature may still be alive here.
void GuidMapCheckAtTurnStart(unsigned turn_start) {
    static unsigned said = ~0u;
    if (CurrentRole() != Role::Guest || !g_have_host || g_host_after >= turn_start) return;
    if (g_refused) RebuildBattleControllers();   // compares again with the creatures there are now
    if (!g_refused || said == g_host_after) return;
    said = g_host_after;
    Logf("guid map: %d slot(s) still disagree with the host at the start of the same turn -- keeping "
         "the previous pairing (%d pair(s))", g_refused, g_pair_count);
}

void GuidMapOnWire(const GuidMapMsg& m) {
    g_from_host = m;
    g_host_after = TurnStartsFromHost();
#ifdef DDCOOP_DEV
    // [diag] test_wrong_lineup=1: once the monsters are paired, every line-up names one that is not here.
    static int wrong = -1;
    if (wrong < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        if (char* slash = strrchr(ini, '\\')) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        wrong = static_cast<int>(DdcIniInt("diag", "test_wrong_lineup", 0, ini));
    }
    if (wrong > 0 && g_pair_count && g_from_host.count) g_from_host.e[0].name_hash ^= 1;
#endif
    if (g_from_host.count > kMaxMapActors) g_from_host.count = kMaxMapActors;
    g_have_host = true;
    CheckLineup();
    const bool rebuilt = Rebuild();
    const bool raised = PairParty();
    if ((rebuilt || raised) && BattleIsLive()) RebuildBattleControllers();   // see GuidMapObserveLocal
}

void GuidMapRefreshParty() {
    if (CurrentRole() != Role::Guest || !g_have_host || !BattleIsLive()) return;
    static ControllerTable none;   // empty: hold nothing back, PairParty skips the paired
    g_party_count = ReadPartyExtras(none, g_party, kMaxMapActors);
    PairParty();
}

// An unpaired guid passes through unchanged ONLY if that number means nothing
// else in the other numbering. Once the two sides number monsters differently,
// a raw guid can name a different creature over there (see Rebuild) -- then the
// answer is 0, "unknown", which every caller reports instead of acting on it.
uint32_t ToWireGuid(uint32_t local) {
    if (!local) return local;
    for (int i = 0; i < g_pair_count; ++i) {
        if (g_pairs[i].local == local) return g_pairs[i].wire;
    }
    for (int i = 0; i < g_pair_count; ++i) {
        if (g_pairs[i].wire == local) return 0;      // that number is another creature there
    }
    return local;
}

uint32_t FromWireGuid(uint32_t wire) {
    if (!wire) return wire;
    for (int i = 0; i < g_pair_count; ++i) {
        if (g_pairs[i].wire == wire) return g_pairs[i].local;
    }
    for (int i = 0; i < g_pair_count; ++i) {
        if (g_pairs[i].local == wire) return 0;      // that number is another creature here
    }
    return wire;
}

void GuidMapClear() {
    g_pair_count = 0;
    g_local_count = 0;
    g_party_count = 0;
    g_have_host = false;
    g_refused = 0;
    g_last_sent_sig = 0;
    g_lineup_checked = false;
    memset(&g_from_host, 0, sizeof(g_from_host));
}

int GuidMapPairs() { return g_pair_count; }

bool GuidMapHasLocal(uint32_t local) {
    for (int i = 0; i < g_pair_count; ++i) if (g_pairs[i].local == local) return true;
    return false;
}

} // namespace ddc
