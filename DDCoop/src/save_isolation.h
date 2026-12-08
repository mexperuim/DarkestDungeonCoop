#pragma once

namespace ddc {

// Make the guest blind to every save profile but its own.
//
// WHY THIS EXISTS. The guest has to command monsters in the HOST'S battle, and
// that only works if both machines hold the same actors: every decision on the
// wire is keyed by guid, and guids come out identical only when both sides are
// literally the same campaign. The relaunch route proved the point by failing --
// a freshly built raid gave the right monsters, a different party, and entirely
// different guids.
//
// The one approach that has ever produced matching parties AND guids is copying
// the host's profile to the guest and loading it. That is proven. Its only
// problem is the loading: the save-slot list contains the player's REAL
// campaigns, and a mis-aimed click loads one. That happened once during this
// work, and automation that CAN do it should not exist.
//
// So rather than aiming carefully, remove the hazard: this makes the guest
// process unable to see any profile directory except the one it is meant to
// use. The list then has exactly one entry, and a wrong click is not merely
// unlikely but impossible.
//
// It only ever HIDES files from one process. Nothing is renamed, moved or
// written, and the host is untouched.
//
// Level 0 off, 1 log which save paths the game asks for (to learn what to
// filter), 2 actually hide them.
bool InstallSaveIsolation(int level, int keep_profile);
void SetSaveIsolationKeep(int keep_profile);

unsigned long SaveIsolationHidden();

// CO-OP SAVES LIVE IN THEIR OWN FOLDER.
//
// Every path under <Documents>\Darkest\profile_N is rewritten to
// <Documents>\Darkest\DDCoop\profile_N, for this process only, so the player's
// own saves are never read or written while the mod is installed. Nothing on
// disk or in Steam is reconfigured: remove the DLL and the game is back on its
// normal saves. Called from DllMain, before the game can look at a save.
bool InstallSaveRedirect(bool on);
// Where this process's profile folders are, under Documents\Darkest: "DDCoop" for
// a game that hosts or plays alone, "DDCoop\joined\<k>" for one that has joined
// somebody (coop_slots.cpp, "SAVE AREAS").
void SetSaveArea(const wchar_t* subdir);
// A campaign slot this process may read but must not change (-1 = none): another
// running game on this PC has it open.
void SetSaveWriteBlock(int slot);
unsigned long SaveWritesBlocked();
void ReportSaveRedirect();   // once the log is open
bool SaveRedirectOn();

// While one of these is alive, this thread sees the real folders -- for the
// Import button, which has to read the player's own saves.
struct ScopedNoRedirect {
    ScopedNoRedirect();
    ~ScopedNoRedirect();
    ScopedNoRedirect(const ScopedNoRedirect&) = delete;
    ScopedNoRedirect& operator=(const ScopedNoRedirect&) = delete;
};

} // namespace ddc
