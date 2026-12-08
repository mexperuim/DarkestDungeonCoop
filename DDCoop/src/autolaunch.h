#pragma once

namespace ddc {

// Start a co-op session from Steam's Play button -- no script.
//
// Players refused to run a PowerShell script, and they were right to: it asks
// them to lower an execution policy for a game mod. Everything the script did
// fits inside the DLL, which the game already loads:
//
//   decide this process is the host        (environment, before anything reads it)
//   start a second Darkest.exe as the guest, with its own settings
//   (the host's save reaches it over the connection, like a remote guest)
//
// Opt-in through ddcoop.ini [coop] auto_launch=1, so installing the mod never
// turns a single-player launch into two windows by surprise. A process that
// already has DD_COOP_ROLE -- the guest this starts, or a script launch -- is
// left alone.

// DllMain, before anything reads the role. Environment writes only: safe under
// the loader lock.
void BootstrapAutoHost();

// Init thread, once the log is open: start the guest window.
void StartAutoGuest();

// Clears a role that came from [coop] role, so it applies to this session only.
// Called from the init thread, never from DllMain: it writes a file.
void ConsumeStickyRole();

bool AutoHostActive();

// The panel's "Splitscreen": open the second window now, as the guest.
bool LaunchLocalGuestWindow();

} // namespace ddc
