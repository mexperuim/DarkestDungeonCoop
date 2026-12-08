#pragma once

#include <cstdint>

namespace ddc {

class Resolver;
struct TileFightMsg;

// Fights the guest follows the host into.
//
// A fight does not start because a party is somewhere. It starts because the
// raid SCREEN reacts to the party stepping onto a tile:
//
//   RaidDisplay::HandleStepOnNewTile
//     -> RaidDisplay::HandleTileContents(ui, tile, knowledge)   rva 0x772F20
//          corridor: StartEncounter at once; room: a queued callback that does
//     -> "Battle!" -> Battle::Create (rva 0x5A1870) -> bs_create
//
// The guest never walks -- it is moved -- so its screen never gets the call, and
// it stood beside the Webbers with its party idle while the host fought them.
//
// A tile is one of the area's 200-byte content records (Area+0x00, type at
// +0xA0), and those records are identical on both machines. So the host hooks
// HandleTileContents and, for a fight tile, sends which area and which record;
// the guest resolves the same record and makes the same call on its own screen.
bool InstallTileFight(const Resolver& res, int enabled);

// Guest: the host just handled this fight tile.
void OnPeerTileFight(const TileFightMsg& m);

// Guest: after the engine tick, once it stands in that area.
void ApplyPendingTileFight();

// A guest: a fight tile from the host is waiting to be replayed here, and can be
// -- this game stands in its area, or the move there is waiting.
bool TileFightOnItsWay();

} // namespace ddc
