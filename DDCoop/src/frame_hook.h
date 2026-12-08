#pragma once
#include <cstdint>

namespace ddc {

class Resolver;

// Hooks Darkest::UpdateLogicInternal (located by string anchor): every per-frame
// job of the mod runs from it. False if it could not be hooked.
bool InstallFrameHook(const Resolver& res);

// The Darkest singleton, learned from the frame tick.
//
// It holds the -firstroombattle record: the flag, up to four monster names and
// the "first room is special" marker (see kDarkest_FirstRoomBattleFlag and
// friends). That is the whole description of an encounter, in a place the mod
// can reach at runtime rather than only on a command line.
uintptr_t DarkestInstance();

} // namespace ddc
