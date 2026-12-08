#pragma once
#include <cstdint>
#include <vector>

namespace ddc {

// Locating non-virtual functions without hardcoding addresses.
//
// The RTTI index (rtti.h) resolves anything with a vtable, which covers the
// message processors. It cannot see a free function like
// Darkest::EnableMultiplayer. Byte-pattern signatures are the usual answer and
// they break on every game patch.
//
// Darkest.exe offers something better: it kept its log and assert format
// strings, and they are unique. "Rules_Initialize - %f\n" is referenced from
// exactly one place -- inside Darkest::EnableMultiplayer. So:
//
//     find the string in .rdata
//       -> find the RIP-relative instruction in .text that references it
//         -> walk to the start of the function containing that instruction
//
// The last step is exact rather than heuristic, because x64 PE files carry a
// .pdata table of RUNTIME_FUNCTION entries giving the bounds of every function.
// A binary search over it turns any interior address into a function entry
// point. Nothing here depends on an address staying put across builds.

class Resolver {
public:
    bool Init();

    // First occurrence of a NUL-terminated string in .rdata/.data, or 0.
    uintptr_t FindString(const char* text) const;

    // Addresses in .text of instructions whose RIP-relative operand points at
    // `target`. Capped at `limit` results.
    std::vector<uintptr_t> FindRefsTo(uintptr_t target, size_t limit = 16) const;

    // Entry point of the function whose .pdata range covers `addr`, or 0.
    uintptr_t FunctionContaining(uintptr_t addr) const;

    // The [begin, end) of the function covering addr, following the same
    // chained-unwind path FunctionContaining does.
    bool FunctionRange(uintptr_t addr, uintptr_t* begin, uintptr_t* end) const;

    // Does `caller` contain a direct CALL to `callee`?
    //
    // Exists to tell two functions apart when a string anchor resolves to both
    // and neither has a unique one -- every anchor inside
    // Battle::Actor_DoAttackSkill is also referenced by the function that calls
    // it. Reference ORDER is not something to depend on across a rebuild;
    // "A calls B" is a fact about the code and survives one.
    bool CallsDirectly(uintptr_t caller, uintptr_t callee) const;

    // Does the function containing `fn` load the address `target` with a
    // RIP-relative lea? Identifies a function by the data it references -- for
    // instance the lambda vtables it constructs, which is what names it in RTTI.
    bool ReferencesAddress(uintptr_t fn, uintptr_t target) const;

    // Every function that loads `target` with a RIP-relative lea. Writes up to
    // `max` entry points into `out` and returns how many.
    //
    // The way to find a function that MSVC left unnamed: RTTI names the lambdas
    // defined inside it, so the function that constructs their vtables is the
    // function RTTI named. Unlike a string anchor, that cannot be shared with an
    // unrelated sibling, and unlike reference order it is a fact about the code.
    size_t FunctionsReferencing(uintptr_t target, uintptr_t* out, size_t max) const;

    // Address of the first 8-byte slot in .rdata/.data holding `target`.
    // Used to find pointer tables by one known member -- e.g. the battle state
    // name table, located from the address of the string "bs_none".
    uintptr_t FindPointerTo(uintptr_t target) const;

    // The whole chain: string -> reference -> enclosing function.
    // `which` picks between multiple referencing functions (usually 0).
    uintptr_t ResolveByStringAnchor(const char* text, size_t which = 0) const;

    uintptr_t module_base() const { return base_; }

private:
    struct Range { uintptr_t begin, end; };
    uintptr_t base_ = 0;
    Range text_{};
    Range pdata_{};
    std::vector<Range> data_;
};

} // namespace ddc
