#pragma once
#include <cstddef>
#include <string>

namespace ddc {

// "Save a bug report" (2026-10-22). Players reported bugs we could not reproduce
// and nobody sent a log: finding three files in a game folder and attaching them
// was too much to ask. One click gathers what we need into one zip in
// Documents\Darkest\DDCoop\bug-reports:
//   ddcoop*.log (+ .prev, the run before a relaunch), ddcoop.ini, and a
//   summary (versions, role, players, ping, the campaign's mod ids).
// Players attach these to PUBLIC posts, so nothing that identifies them goes in:
// IP addresses (v4 and v6) and the configured host, the Windows account name
// and home folder, the PC name, Steam ids and e-mail addresses are masked, and
// the game's app.log (PlayFab account id) is left out.
//
// True on success; `out` gets the zip's full path, or why it failed.
bool SaveBugReport(char* out, size_t cap);

// What identifies this player, masked in place: the list above, plus the session
// password and the Steam invite code. Also run on every log line that is sent to the
// other players (shared_log.cpp), before it is sent.
void MaskPrivate(std::string* s);
#ifdef DDCOOP_DEV
// Developer test: names with a space and other letters, to be masked like the real ones.
std::string MaskTestLine();
#endif

// Opens Explorer with the zip selected.
void ShowBugReport(const char* zip_path);

} // namespace ddc
