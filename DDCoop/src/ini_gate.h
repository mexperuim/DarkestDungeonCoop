// ini_gate.h -- which settings a RELEASE build will listen to.
//
// The mod has grown a long list of developer switches: [diag] (test hooks, the
// harness's remote input and screenshots, auto-play), [experiment], [probe], and
// most of [net] and [coop] (feature switches, slots, the role to start in). A
// release must not carry them -- and "the shipped ini has no [diag] section" was
// only a promise about one file: anyone could add the section back.
//
// So every read of ddcoop.ini goes through these two functions. In a release
// build (the default) they answer with the caller's built-in default for
// everything except the few settings a player owns:
//
//     [net]  port, host_ip          (the Connection panel writes them)
//     [coop] teams, width, height, player_name   (Teams; Splitscreen; the display name)
//     [ui]   everything             (panel placement)
//     [log]  window                 (the live log window, on by default)
//
// A developer build (Build.ps1 -Dev, /DDDCOOP_DEV) passes everything through,
// and is what the test harness needs. tools\make_release.py refuses to package
// one. Sections that belong to other files (the co-op slot index) pass through
// in both.
#pragma once

#include <windows.h>

UINT DdcIniInt(LPCSTR section, LPCSTR key, INT fallback, LPCSTR file);
DWORD DdcIniStr(LPCSTR section, LPCSTR key, LPCSTR fallback, LPSTR out, DWORD cap, LPCSTR file);
// The session password: [net] password -- or, in a developer build only, [diag] test_password when
// set (the security tests give one player a different secret, e.g. the host's Steam invite code).
void DdcReadPassword(LPSTR out, DWORD cap, LPCSTR file);

// True in a developer build only.
bool DdcDevBuild();
