#pragma once

namespace ddc {

// Make the game keep its saves in plain files we can copy.
//
// WHY THIS EXISTS. Co-op needs the guest to play the HOST'S campaign, and the
// only way that has ever produced matching parties and matching actor guids is
// for both machines to hold the same save. Copying it seemed trivial and was
// not: every copy went into
//
//     C:\Games\userdata\<id>\262060\remote\profile_N
//
// which is the STEAM CLOUD backing store. The game does not read saves from
// there through the filesystem. Proof, from hooks on KernelBase installed before
// the front end scans profiles: a successful load performs thousands of file
// calls and not one of them touches that directory, while it does probe
//
//     C:\Users\<user>\Documents\Darkest\profile_N\persist.game.json
//
// and find it empty. So the copies landed somewhere the game never looks, the
// guest found no campaign, and it built a new one from scripts\starting_save.
// That is the whole reason the guest kept waking up on the Old Road.
//
// THE SWITCH. The engine already supports both, and picks between them on one
// byte. In the slot-name builder:
//
//     pcVar1 = "steam_profile_%d";
//     if (DAT_14117bfe8 == '\0') pcVar1 = "profile_%d";
//
// and the same flag gates SteamInternal_ContextInit elsewhere. Clear it and the
// game uses local files under Documents\Darkest -- ordinary files, which can be
// copied, verified and shipped over a socket.
//
// It is held down every frame rather than set once, because Steam
// initialisation runs after the mod attaches and would otherwise set it back.
//
// THE COST, STATED PLAINLY: campaigns already living in Steam storage are not
// visible in local mode until their files are copied across. That is a one-time
// migration of a directory, not a conversion -- the files are the same DSON
// either way.
void InstallStorageMode(int local_saves);

// Every frame, on the game thread.
void PollStorageMode();

// Did the flag actually change, and does it still read as we set it?
bool StorageModeIsLocal();

} // namespace ddc
