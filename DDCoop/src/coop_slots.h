#pragma once

#include <cstddef>
#include <cstdint>

namespace ddc {

// Co-op saves live in their own folder: Documents\Darkest\DDCoop\profile_N.
//
// The game's own saves -- Steam Cloud and Documents\Darkest\profile_N -- are
// never read or written while the mod is installed (save_isolation.cpp redirects
// every profile path into this folder). Remove the mod and the game is back on
// the player's own saves, untouched.
//
// Inside the folder, ddcoop_slots.ini records who each slot belongs to:
//   host_id / host_estate    a campaign this PC hosts (random id, made once)
//   guest_id / guest_label   a copy of someone else's campaign, by its id
// A guest reuses the slot tagged with the host's campaign id, otherwise claims
// an EMPTY slot, otherwise refuses. A slot that has files is never overwritten
// unless it is tagged as this same campaign's copy.

// Campaign slots are profile_0 .. profile_8; profile_9 is the Butcher's Circus
// profile, which the redirect leaves alone.
constexpr int kCoopSlots = 9;

// SAVE AREAS -- one folder per running game, never shared.
//
//   DDCoop\profile_N             the co-op campaigns this PC hosts (or plays alone)
//   DDCoop\joined\<k>\profile_N  copies of OTHER players' campaigns, received by a
//                                game that joined them. One <k> per running game,
//                                held by a lock for as long as that game runs.
//
// A game that joins never reads or writes the hosted campaigns, and two games that join from one PC
// never share a folder: writing one slot at the same moment leaves a torn save that crashes the
// game.
bool CoopRoot(char* out, size_t cap);     // this game's own area (see above)
bool CoopBaseRoot(char* out, size_t cap); // ...\Documents\Darkest\DDCoop, always
// DllMain, right after the save redirect goes in: a game started as a guest takes
// its joined-games folder before the game reads a single save.
void SaveAreaAtStartup();
// The role was chosen in the panel.
void SaveAreaOnRole(bool guest);
int  GuestSaveArea();                     // <k>, or 0 for the hosted campaigns
// This game listed its save slots from the hosted campaigns and became a guest
// afterwards: its menu describes the wrong folder until it has restarted.
bool GuestSaveAreaAdoptedLate();
// Joining moves this game to another save folder: only where no campaign of this PC is open and no save is
// still on its way to the disk. Anywhere else the open campaign would go on saving into the wrong folder,
// and a save half written at that moment would be split between the two.
bool JoiningIsSafe();
// The menu has read its slots again, from the joined-games folder: hosting from here needs a restart
// now, or one of this PC's own campaigns would be loaded through the list of another one.
void MenuListsJoinedGames();
// ONE GAME PER CAMPAIGN. Called when a campaign load starts / the game is back at
// its menu. If another running game on this PC already has that campaign open,
// this one may read it but every write to it is refused, and SaveProblem() says so.
void SaveSlotOnLoad(int slot);
void SaveSlotOnMenu();
const char* SaveProblem();                // "" when there is none
void SetSaveProblem(const char* text);
bool NormalRoot(char* out, size_t cap);   // ...\Documents\Darkest (the game's own)
bool CoopSlotDir(int slot, char* out, size_t cap);

// Any save file (*.json) in co-op slot N?
bool CoopSlotHasCampaign(int slot);

// The estate name stored in a profile folder's persist.game.json ("" if none).
bool ReadEstateName(const char* profile_dir, char* out, size_t cap);

// Host: the id of the campaign in co-op slot N, created on first use and renewed
// if the slot now holds a different estate. 0 if the slot is empty.
uint64_t HostCampaignId(int slot, char* estate, size_t cap);

// Guest: where the host's campaign `id` goes. -1 = no free slot.
// `preferred` (>= 0): this game's own named slot ([net] coop_profile, or the test
// harness's DD_COOP_GUEST_PROFILE), used when it is empty or already holds this
// campaign. Two guests on ONE PC share the co-op folder: without their own slots
// both chose the same one and wrote it at the same moment ("SOME FAILED").
int ChooseGuestSlot(uint64_t id, int exclude, bool* reused, int preferred = -1);
void TagGuestSlot(int slot, uint64_t id, const char* label);

struct CoopSlotInfo {
    bool has_campaign;
    char estate[64];
    bool hosted;          // this PC hosts it
    bool guest_copy;      // a copy of someone else's campaign
    char label[64];       // the host's estate name, for guest copies
};
void DescribeCoopSlot(int slot, CoopSlotInfo* out);

// A campaign outside the co-op folder that can be imported.
struct ImportSource {
    char path[260];
    char where[32];       // "This PC" / "Steam Cloud"
    int  slot;            // profile_N it came from
    char estate[64];
};
int ListImportSources(ImportSource* out, int max);
// Copy (never move) a campaign into the first empty co-op slot. Returns the
// slot, or -1 with a reason in `why`.
int ImportCampaign(const ImportSource& src, char* why, size_t cap);

// SAVE POINTS: a copy of a co-op campaign kept aside under a name.
//
// A fight cannot be replayed once it is over, which makes testing anything in
// battle a matter of walking to the next one. A save point is just the campaign
// folder copied to DDCoop\savepoints\<name>; restoring copies it back into the
// slot. The guest needs nothing: it receives the restored campaign on rejoin.
constexpr int kMaxSavePoints = 24;
constexpr int kSavePointNameLen = 48;

int ListSavePoints(char (*names)[kSavePointNameLen], int max);
// Both return false with a reason in `why`.
bool SaveSavePoint(const char* name, int slot, char* why, size_t cap);
// `slot` < 0 (the main menu, where no campaign is loaded) restores into the slot
// the save point was taken from.
bool LoadSavePoint(const char* name, int slot, char* why, size_t cap);
int SavePointSlot(const char* name);

// Already taken? The panel asks before overwriting.
bool SavePointExists(const char* name);

// When a save point was taken, and the room the party was in. False for one
// saved before this was recorded -- those simply show no detail rather than
// claiming something untrue.
bool SavePointInfo(const char* name, char* when, size_t when_cap,
                   char* where, size_t where_cap);

// Delete one save point. Files and folder, inside DDCoop\savepoints only.
bool DeleteSavePoint(const char* name, char* why, size_t cap);

// Start this game again with the same command line, and end this process.
// Refuses (returns false) if this process was itself started for `tag`, so a
// slot the menu will not show cannot cause a restart loop.
bool RestartGame(const char* why, int tag);

// The guest's panel line: which slot holds the host's campaign, or why none.
void SetGuestSlotStatus(const char* text);
const char* GuestSlotStatus();

} // namespace ddc
