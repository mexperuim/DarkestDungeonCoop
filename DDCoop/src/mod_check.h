#pragma once
#include <cstdint>

namespace ddc {

// Do both machines have the same mods?
//
// WHY IT MATTERS MORE THAN IT LOOKS. Co-op works by both sides holding the same
// campaign, and every decision on the wire is keyed by actor guid and skill id.
// Mods add and renumber exactly those things. Two installs that disagree about
// which mods are loaded will not desync loudly -- they will resolve the same
// skill id to different skills, and the fight will simply be wrong, in ways that
// look like a bug in the mod rather than a missing subscription.
//
// The save says what it needs. persist.game.json carries, in order:
//
//     persistent_ugcs  applied_ugcs_1_0
//       "0" name <u32 len> "2430886866" source <u32 len> "Steam"
//       "1" name <u32 len> "946034275"  source <u32 len> "Steam"
//       ...
//     presented_dlc  dlc  "0" name <u32 len> "arena_mp" ...
//
// so the required set is read straight out of the file the mirror already
// copies, rather than inferred from what happens to be installed.
//
// WHAT IT CANNOT FIX. A mod that has been unsubscribed or removed is simply
// gone; nothing here restores it. The point is to say so plainly, by id, before
// a fight silently misbehaves -- the failure the player already described as
// "the mods for my other games aren't properly loaded, so loading those games is
// dangerous".

constexpr int kMaxMods = 32;
constexpr int kModIdLen = 24;
// Long enough for real Workshop titles ("Backless & Bloody Plague Doctor
// Skin") without making the message wasteful.
constexpr int kModNameLen = 64;

struct ModList {
    int32_t count;
    char id[kMaxMods][kModIdLen];
    // The human-readable title, read from the mod's project.xml BY THE HOST.
    //
    // It has to travel with the id, because the machine that needs to name a
    // mod is precisely the one that does not have it: a guest missing
    // 2430886866 has no project.xml to read a title out of. Empty when the host
    // could not read one either, and the id is then shown alone.
    char name[kMaxMods][kModNameLen];
};

// Read the mods a save requires. `save_dir` is the profile directory; the file
// read is persist.game.json inside it. Returns false only when the file cannot
// be read at all -- a campaign with no mods is a success with count 0.
bool ReadRequiredMods(const char* save_dir, ModList* out);

// Is this mod present on THIS machine? Steam ids resolve to a workshop content
// directory; anything else is looked for under the install's mods folder.
bool ModIsInstalled(const char* id);

// The profile directory the game is currently using, e.g.
// C:\Users\<user>\Documents\Darkest\profile_0. Empty if it cannot be determined.
bool CurrentSaveDir(char* out, size_t cap);

// Test hook: point mod lookup at a different directory, so the MOD MISMATCH
// path can be exercised without unsubscribing or renaming real mods.
void OverrideWorkshopRoot(const char* path);

// Host: publish what this campaign needs, once it is loaded.
void SendModListIfHost();

// Every game, once per loaded campaign: did the game really load the campaign's mods? "Installed" does
// not say so -- the game skips a mod it does not find in its own list without a word.
void CheckLoadedMods();
// The campaign loaded here lacks mods that its save asks for and that are installed.
bool CampaignModsMissing();

// Guest: called when the host's list arrives.
void OnPeerModList(const ModList& m);

// For the overlay. `missing` is filled with the ids this machine lacks; the
// return value is how many. Zero means the two sides agree.
int ModMismatch(char out[kMaxMods][kModIdLen], char names[kMaxMods][kModNameLen], int max);

// The title of a locally installed mod, from its project.xml. False when the
// mod is absent or carries no <Title>.
bool ReadModTitle(const char* id, char* out, size_t cap);

// True once the host's list has been received, so the panel can distinguish
// "no mismatch" from "nothing known yet".
bool PeerModsKnown();

// How many mods the host's campaign requires, for the panel's summary line.
int PeerModCount();

} // namespace ddc
