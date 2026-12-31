// controller.cpp -- who commands which actor.
//
// The Battle keeps one array of every actor in the fight, heroes and monsters
// together, ordered by initiative; Battle+0xA0 indexes it to say whose turn it
// is. Observed live: indices ran 1,2,3,6,0,4 across six monster turns, and the
// same actor appeared twice with rank masks 0x8 then 0x4 -- it had moved from
// rank 4 to rank 3 mid-battle. So this table is rebuilt per turn rather than
// cached once: ranks, and therefore which skills are legal, change as the
// fight goes on.
//
// Heroes are told apart from monsters by vptr, matched against the Hero and
// Monster vtables the RTTI index resolves by name. That keeps the distinction
// patch-proof, unlike anything based on a field offset.

#include "controller.h"

#include <windows.h>
#include <cstring>

#include "dd_offsets.h"
#include "seats.h"
#include "log.h"
#include "net.h"
#include "rtti.h"

namespace ddc {
using namespace off;   // dd_offsets.h
namespace {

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

// Bytes of one UTF-8 character starting at p (printable ASCII, or a complete,
// well-formed multi-byte sequence), or 0 if p does not start one.
//
// NAMES IN OTHER LANGUAGES (2026-11-12). The reader below used to keep printable
// ASCII only, which cut "Garde pelagique" (with its e-acute) to "Garde p" and left
// Russian, Japanese, Korean and Chinese names empty. The rule was not only
// fussiness: it is also what tells a name at Actor+0x08 from the heap pointer
// that can sit there instead. A real UTF-8 sequence keeps that: a pointer's bytes
// almost never form one, and anything that is not one still stops the read.
size_t Utf8CharLen(const unsigned char* p, size_t left) {
    const unsigned char c = p[0];
    if (c >= 0x20 && c < 0x7F) return 1;
    size_t len = 0;
    if (c >= 0xC2 && c <= 0xDF) len = 2;
    else if (c >= 0xE0 && c <= 0xEF) len = 3;
    else if (c >= 0xF0 && c <= 0xF4) len = 4;
    else return 0;
    if (len > left) return 0;
    for (size_t i = 1; i < len; ++i) {
        if ((p[i] & 0xC0) != 0x80) return 0;
    }
    return len;
}

// Copies whole characters only, so a long name is cut between characters.
size_t CopyUtf8Name(const char* src, char* out, size_t n) {
    const unsigned char* p = reinterpret_cast<const unsigned char*>(src);
    size_t k = 0;
    while (k + 1 < n) {
        const size_t len = Utf8CharLen(p + k, n - 1 - k);
        if (!len) break;
        for (size_t i = 0; i < len; ++i) out[k + i] = static_cast<char>(p[k + i]);
        k += len;
    }
    out[k] = 0;
    return k;
}

void ReadName(uintptr_t actor, char* out, size_t n) {
    out[0] = 0;

    // Actor+0x08 is the actor's own display name as an inline (SSO) string --
    // "Wilbur", "Reynauld", "Swine Prince". This must be tried FIRST: the class
    // walk below fails for heroes, and when it did the function returned early
    // and never reached this, which is why heroes logged as "?" even though
    // their names were sitting right here.
    {
        const char* inl = reinterpret_cast<const char*>(actor + kActor_Name);
        if (!IsBadReadPtr(inl, n) && inl[0] != ' ' &&
            Utf8CharLen(reinterpret_cast<const unsigned char*>(inl), n) > 0) {
            if (CopyUtf8Name(inl, out, n) > 0) return;
        }
    }

    uintptr_t vtbl = 0;
    if (!SafeRead(actor, &vtbl) || !vtbl) return;
    uintptr_t get_defn = 0;
    if (!SafeRead(vtbl + off::kActorVtbl_GetDefinition * 8, &get_defn) || !get_defn) return;

    uintptr_t defn = 0;
    __try {
        defn = reinterpret_cast<uintptr_t(*)(uintptr_t)>(get_defn)(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    uintptr_t cls = 0;
    if (!SafeRead(defn + off::kDefn_Class, &cls) || !cls) return;

    // Fallback for an actor with no display name of its own: the class name,
    // which is shared by every copy of a monster type.
    const char* p = reinterpret_cast<const char*>(cls + 8);
    if (IsBadReadPtr(p, 1)) return;
    size_t i = 0;
    for (; i + 1 < n && p[i] >= 0x20 && p[i] < 0x7F; ++i) out[i] = p[i];
    out[i] = 0;
}

} // namespace

// The actor's CLASS name -- "skeleton_rabble", not "Bone Rabble".
//
// ReadName above prefers the display name at Actor+0x08 and only falls back to
// this, so for a monster the class name is never reached. But the class name is
// the one the engine takes on the command line: -firstroombattle names monsters
// by identifier, and the Darkest singleton stores up to four of them.
//
// That makes this the missing half of describing an encounter over the wire.
// The host can say WHICH monsters it is fighting in the vocabulary the engine
// itself accepts, rather than in the vocabulary shown to the player.
void ActorClassName(uintptr_t actor, char* out, size_t n) {
    if (!out || n == 0) return;
    out[0] = 0;
    uintptr_t vtbl = 0;
    if (!SafeRead(actor, &vtbl) || !vtbl) return;
    uintptr_t get_defn = 0;
    if (!SafeRead(vtbl + off::kActorVtbl_GetDefinition * 8, &get_defn) || !get_defn) return;

    uintptr_t defn = 0;
    __try {
        defn = reinterpret_cast<uintptr_t(*)(uintptr_t)>(get_defn)(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    if (!defn) return;

    uintptr_t cls = 0;
    if (!SafeRead(defn + off::kDefn_Class, &cls) || !cls) return;
    const char* p = reinterpret_cast<const char*>(cls + 8);
    if (IsBadReadPtr(p, 1)) return;
    size_t i = 0;
    for (; i + 1 < n && p[i] >= 0x20 && p[i] < 0x7F; ++i) out[i] = p[i];
    out[i] = 0;
}

// The actor's stable id, for use on the wire.
//
// It is NOT a field. Scanning Actor+0..0x1200 for a stable, unique uint32 found
// nothing but heap pointers and the name string -- because the id is fetched
// through a virtual getter. Actor::ClearGuardByActorGuid(unsigned int) calls
// vtable slot 5 on the actor and compares the result against its argument:
//
//     local_60 = (**(code **)(*param_1 + 0x28))(param_1);   // 0x28/8 = slot 5
//
// This is the identity the transport needs. An array index cannot serve: the
// same Swine Prince was index 3 and index 5 in one fight, because the actor
// array is initiative-ordered and initiative is re-rolled each round.
// Guid reuse watch.
//
// A guid is the wire's actor identity, so if the engine ever hands the same guid
// to a different actor while the old one still matters, a decision can name the
// wrong target on the far side. The reachable case is a summoner: a spawned
// monster taking a guid that a CORPSE still carries -- corpses keep the dead
// actor's guid and are still targetable.
//
// Pointer reuse alone is not proof (the allocator recycles), so this reports the
// pairing and leaves the judgement to the log rather than crying wolf.
namespace {
struct GuidSeen { unsigned guid; uintptr_t actor; char name[48]; };
GuidSeen g_seen[32] = {};
int g_seen_count = 0;
unsigned long g_reuse_hits = 0;
}  // namespace

void NoteGuid(unsigned guid, uintptr_t actor, const char* name) {
    if (!guid || !actor) return;
    for (int i = 0; i < g_seen_count; ++i) {
        if (g_seen[i].guid != guid) continue;
        if (g_seen[i].actor == actor) return;            // same actor, nothing new
        ++g_reuse_hits;
        Logf("GUID REUSE #%lu: guid=%u was %s (%p), now %s (%p) -- the wire cannot "
             "tell these apart", g_reuse_hits, guid,
             g_seen[i].name[0] ? g_seen[i].name : "?",
             reinterpret_cast<void*>(g_seen[i].actor),
             (name && name[0]) ? name : "?", reinterpret_cast<void*>(actor));
        g_seen[i].actor = actor;
        if (name) { strncpy_s(g_seen[i].name, name, _TRUNCATE); }
        return;
    }
    if (g_seen_count >= 32) return;
    GuidSeen& e = g_seen[g_seen_count++];
    e.guid = guid;
    e.actor = actor;
    if (name) strncpy_s(e.name, name, _TRUNCATE);
}

unsigned long GuidReuseCount() { return g_reuse_hits; }

void ActorName(uintptr_t actor, char* out, size_t n) {
    ReadName(actor, out, n);
}

unsigned ActorGuid(uintptr_t actor) {
    uintptr_t vtbl = 0;
    if (!SafeRead(actor, &vtbl) || !vtbl) return 0;
    uintptr_t fn = 0;
    if (!SafeRead(vtbl + 5 * 8, &fn) || !fn) return 0;
    __try {
        return reinterpret_cast<unsigned(*)(uintptr_t)>(fn)(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}


const char* ControllerName(Controller c) {
    switch (c) {
    case Controller::Local:  return "LOCAL";
    case Controller::Remote: return "REMOTE";
    default:                 return "ai";
    }
}

bool ControllerTable::Build(uintptr_t battle, const RttiIndex& rtti) {
    count_ = 0;
    if (!battle) return false;

    uintptr_t begin = 0, end = 0;
    if (!SafeRead(battle + off::kBattle_ActorArray, &begin)) return false;
    if (!SafeRead(battle + off::kBattle_ActorArrayEnd, &end)) return false;
    if (!begin || end <= begin) return false;

    const VTable* hero_vt = rtti.PrimaryVTable("Hero");
    const VTable* monster_vt = rtti.PrimaryVTable("Monster");
    const uintptr_t hero_vptr = hero_vt ? reinterpret_cast<uintptr_t>(hero_vt->table) : 0;
    const uintptr_t monster_vptr = monster_vt ? reinterpret_cast<uintptr_t>(monster_vt->table) : 0;

    const size_t entries = (end - begin) / off::kBattleActorEntryStride;
    for (size_t i = 0; i < entries && count_ < kMaxSlots; ++i) {
        uintptr_t actor = 0;
        if (!SafeRead(begin + i * off::kBattleActorEntryStride, &actor) || !actor) continue;

        ActorSlot& s = slots_[count_];
        s.actor = actor;
        s.index = static_cast<int>(i);

        uintptr_t vptr = 0;
        SafeRead(actor, &vptr);
        // Anything that is not recognisably a Hero is treated as a monster.
        // Getting this backwards would hand the remote player the heroes, so
        // the positive test is on Hero specifically.
        s.is_hero = (hero_vptr && vptr == hero_vptr);
        const bool known_monster = (monster_vptr && vptr == monster_vptr);

        SafeRead(actor + off::kActor_RankMask, &s.rank_mask);
        s.guid = ActorGuid(actor);
        ReadName(actor, s.name, sizeof(s.name));
        NoteGuid(s.guid, actor, s.name);

        s.controller = (!s.is_hero && !known_monster) ? Controller::AI : Controller::Remote;
        ++count_;
    }

    // Who commands each actor, from the seats the host assigned (seats.h) --
    // and it MUST depend on which player this process is.
    //
    // This once read `is_hero ? Local : Remote` unconditionally, so both
    // processes believed they owned the heroes and neither owned the monsters --
    // an ownership model that agreed with itself on one machine and
    // contradicted the other.
    //
    // An actor is Local on the machine of the player who has its seat, Remote
    // everywhere else. Unknown = the host's: a guest that has not heard can only
    // wait, never decide. Monsters nobody is seated on are the game's, and "the
    // game's" is still decided on ONE machine: the host's are Local and played
    // by the engine's own AI (MonsterAutoBattle), so each decision travels to the
    // guests exactly as a player's would. Running the AI on every machine would
    // be several dice rolls for one choice.
    //
    // The host seats the fight first: new monsters, spawns, units whose player
    // left their team. A process with no role owns everything, so an
    // unconfigured single-player session is never gated out of its own game.
    const Role role = CurrentRole();
    if (role == Role::Host) SeatFight(slots_, count_);
    for (int i = 0; i < count_; ++i) {
        ActorSlot& s = slots_[i];
        if (s.controller == Controller::AI) continue;   // unrecognised: the game's own AI
        if (role == Role::None) { s.controller = Controller::Local; continue; }
        uint8_t seat = ActorSeat(s);
        if (seat == kGameSeat) seat = 0;                // the host runs the game's monsters
        s.controller = seat == MyPlayer() ? Controller::Local : Controller::Remote;
    }
    return count_ > 0;
}

const ActorSlot* ControllerTable::At(int index) const {
    for (int i = 0; i < count_; ++i) {
        if (slots_[i].index == index) return &slots_[i];
    }
    return nullptr;
}

// Is this cached pointer still one of the battle's actors?
//
// THE TABLE IS NOT REBUILT WHEN SOMETHING DIES. It is rebuilt at
// bs_turn_select_skill and bs_turn_select_targets, which a turn reaches only if
// it actually happens. A monster that bleeds to death in
// bs_before_turn_DOT_check_for_death never gets a turn: the engine jumps
// straight to bs_after_turn, so neither rebuild state is visited and the table
// keeps pointing at the destroyed actor for the rest of the fight.
//
// That killed the guest in a live hallway fight. A Drowned Thrall was picked as
// the monster to ask the player about, died to its own DOT one state later, and
// the per-frame prediction loop went on calling a VIRTUAL function through the
// freed object. An indirect call through a recycled vtable does not raise an
// access violation you can catch -- it jumps into whatever is there now -- which
// is why those crashes left no exception and no dump.
//
// So nothing dereferences a cached actor without asking the engine first
// whether it still owns it. Sixteen pointer compares per frame.
bool ActorStillInBattle(uintptr_t battle, uintptr_t actor) {
    if (!battle || !actor) return false;

    uintptr_t begin = 0, end = 0;
    if (!SafeRead(battle + off::kBattle_ActorArray, &begin)) return false;
    if (!SafeRead(battle + off::kBattle_ActorArrayEnd, &end)) return false;
    if (!begin || end <= begin) return false;

    const size_t entries = (end - begin) / off::kBattleActorEntryStride;
    for (size_t i = 0; i < entries && i < 64; ++i) {
        uintptr_t cur = 0;
        if (!SafeRead(begin + i * off::kBattleActorEntryStride, &cur)) continue;
        if (cur == actor) return true;
    }
    return false;
}

const ActorSlot* ControllerTable::ByActor(uintptr_t actor) const {
    for (int i = 0; i < count_; ++i) {
        if (slots_[i].actor == actor) return &slots_[i];
    }
    return nullptr;
}

const ActorSlot* ControllerTable::ByGuid(unsigned guid) const {
    if (!guid) return nullptr;
    for (int i = 0; i < count_; ++i) {
        if (slots_[i].guid == guid) return &slots_[i];
    }
    return nullptr;
}

// THE ENGINE'S ACTING ACTOR, found in the table by pointer -- not the table's slot
// at the engine's index (2026-10-24). The table is in the order of the round it was
// built in; a new round's initiative roll re-sorts the engine's array, and the
// engine runs that round's first turn (states 17-29) inside one update -- the
// hooks that ask "whose turn" run there, before the frame poll rebuilds. Slot 0
// was still last round's Dismas while the engine's was the Foreman: a guest
// "waited for Dismas", its stall check proved the host was on another unit, and
// it reloaded -- after every new round of a Farmstead fight (reinforcements and a
// two-action Foreman reorder rounds the most).
const ActorSlot* ControllerTable::Current(uintptr_t battle) const {
    unsigned idx = 0;
    if (!SafeRead(battle + off::kBattle_CurrentActorIndex, &idx)) return nullptr;
    uintptr_t begin = 0, end = 0, actor = 0;
    if (!SafeRead(battle + off::kBattle_ActorArray, &begin) || !begin ||
        !SafeRead(battle + off::kBattle_ActorArrayEnd, &end) ||
        begin + (idx + 1) * off::kBattleActorEntryStride > end ||
        !SafeRead(begin + idx * off::kBattleActorEntryStride, &actor) || !actor) {
        return At(static_cast<int>(idx));
    }
    const ActorSlot* at = At(static_cast<int>(idx));
    if (at && at->actor == actor) return at;
    return ByActor(actor);   // nullptr: not in the table yet, as for an index past it
}

void ControllerTable::Log() const {
    LogV("controller table: %d actor(s)", count_);
    for (int i = 0; i < count_; ++i) {
        const ActorSlot& s = slots_[i];
        LogV("   [%2d] %-22s %-7s %-6s guid=%-10u rankMask=0x%X  actor=%p",
             s.index, s.name[0] ? s.name : "?", s.is_hero ? "hero" : "monster",
             ControllerName(s.controller), s.guid, s.rank_mask,
             reinterpret_cast<void*>(s.actor));
    }
}

} // namespace ddc
