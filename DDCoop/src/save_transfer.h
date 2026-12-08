#pragma once

#include <cstdint>

namespace ddc {

struct SaveBeginMsg;
struct SaveChunkHeader;
struct SaveEndMsg;

// The campaign itself, over the connection.
//
// Every join and re-sync used to copy files from profile_<host> to
// profile_<guest> inside one Documents\Darkest folder, which only works when
// both windows are on the same PC. Now the host streams the profile's save files
// (*.json) over the socket and the guest writes them into its own slot, so a
// guest on another machine receives the same campaign. It is also used on one
// PC, which is how the remote path gets tested without a second machine.
//
// The guest holds the whole set in memory and writes nothing until every file
// and every byte has arrived: a torn campaign is worse than a late one.
//
// The guest chooses WHERE: the co-op slot already tagged with this campaign's
// id, else an empty one, else nowhere (coop_slots.h). A slot holding anything
// else is never written.
void InstallSaveTransfer(int enabled);
bool SaveTransferOn();
// persist.game.json on disk: 1 = standing in a dungeon, 0 = in the Hamlet, -1 unreadable.
int SaveFileInRaid(const char* persist_game_path);

// Host: stream every save file in `dir`, naming the campaign. Returns the
// number of files sent, or -1 if a file could not be read (the guest is then
// told nothing).
int StreamProfile(const char* dir, uint64_t campaign_id, const char* label);

// Guest.
void OnSaveBegin(const SaveBeginMsg& m);
void OnSaveChunk(const SaveChunkHeader& h, const char* data, int len);
void OnSaveEnd(const SaveEndMsg& m);

// A received campaign waits while the engine is still writing its own save
// (EngineSaveInFlight); PollSaveTransfer, every frame, puts it in place after.
bool SaveTransferHeld();
void PollSaveTransfer();

} // namespace ddc
