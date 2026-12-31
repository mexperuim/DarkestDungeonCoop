#pragma once

namespace ddc {

// Make the game keep its saves in plain files we can copy.
//
// Co-op needs every game to hold the host's save. Steam's cloud storage cannot be written
// through ordinary files: a save copied into userdata\<id>\262060\remote is never seen by
// the game. The engine supports plain files too and picks between them on one byte, which
// also chooses the folder name ("steam_profile_%d" or "profile_%d"). Cleared, the game uses
// ordinary files, which can be copied, checked and sent.
//
// It is held down every frame rather than set once, because Steam initialisation runs after
// the mod attaches and would otherwise set it back.
//
// THE COST: campaigns already in Steam storage are not visible in this mode until their
// files are copied across. The files are the same either way.
void InstallStorageMode(int local_saves);

// Every frame, on the game thread.
void PollStorageMode();

// Did the flag actually change, and does it still read as we set it?
bool StorageModeIsLocal();

} // namespace ddc
