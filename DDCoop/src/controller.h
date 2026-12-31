#pragma once
#include <cstddef>
#include <cstdint>

namespace ddc {

class RttiIndex;

// WHO DECIDES WHAT AN ACTOR DOES on this machine, for the fight that is on.
//
// It follows from the seats (seats.h: which player commands which unit): this player's own
// units are Local, every other player's are Remote, and monsters nobody commands are the
// game's (AI on the host, Remote on the guests, who play the host's outcome). Co-op and PvP
// are the same code with different seats.
//
// Owns: the table of the fight's actors (ControllerTable, rebuilt each round).
// Changed by: battle_probe.cpp only. Tests: tools/qt.py fight, monster_pick.
enum class Controller : uint8_t {
    AI = 0,      // the game's own brain decides
    Local = 1,   // the player at this machine decides
    Remote = 2,  // the player at the other machine decides
};

const char* ControllerName(Controller c);

// The actor's stable network identity, via vtable slot 5. Verified identical
// for the same actor across two live processes, which is what makes it usable
// as the wire's actor reference. Returns 0 if the call cannot be made.
unsigned ActorGuid(uintptr_t actor);

// The actor's display name, read straight from the object. Works even when the
// actor is not (yet) in a controller table.
void ActorName(uintptr_t actor, char* out, size_t n);

// The actor's CLASS name -- the identifier the engine accepts on the command
// line ("skeleton_rabble"), not the display name shown to the player ("Bone
// Rabble"). This is what lets the host describe an encounter to the guest.
void ActorClassName(uintptr_t actor, char* out, size_t n);

// Records guid -> actor and logs loudly if a guid ever moves to a different
// actor. Called for every actor in a rebuilt table and for every decision
// target, including corpses, which the table does not hold.
void NoteGuid(unsigned guid, uintptr_t actor, const char* name);
unsigned long GuidReuseCount();

// True while `actor` is still in the battle's live actor array. A cached
// ActorSlot::actor outlives the thing it points at whenever a death skips the
// turn that would have rebuilt the table, so this is asked before any read --
// and unconditionally before any virtual call -- through a cached pointer.
bool ActorStillInBattle(uintptr_t battle, uintptr_t actor);

// One actor in the battle's initiative array.
struct ActorSlot {
    uintptr_t actor = 0;
    int index = -1;          // position in the Battle actor array
    bool is_hero = false;
    unsigned rank_mask = 0;  // bit N = rank N+1, live (actors move mid-battle)
    unsigned guid = 0;       // stable id from Actor vtable slot 5 -- the wire identity
    char name[48] = {};
    Controller controller = Controller::AI;
};

// Reads the battle's actor array and assigns a controller to each actor.
//
// Heroes and monsters are told apart by comparing an actor's vptr against the
// Hero and Monster vtables from the RTTI index -- by class name, so it survives
// a game patch, unlike anything offset-based.
class ControllerTable {
public:
    // `rtti` supplies the Hero/Monster vtables. Safe to call every battle.
    bool Build(uintptr_t battle, const RttiIndex& rtti);

    int count() const { return count_; }
    const ActorSlot* slots() const { return slots_; }
    const ActorSlot* At(int index) const;
    const ActorSlot* ByActor(uintptr_t actor) const;
    const ActorSlot* ByGuid(unsigned guid) const;

    // The actor whose turn it is, per Battle's current-actor index.
    const ActorSlot* Current(uintptr_t battle) const;

    // Forget everything. The Battle object is reused between fights, so a table
    // left standing from the last one would hand out dead actors and stale
    // guids to the next.
    void Clear() { count_ = 0; }

    void Log() const;

private:
    static constexpr int kMaxSlots = 16;
    ActorSlot slots_[kMaxSlots];
    int count_ = 0;
};

} // namespace ddc
