// settings_file.cpp -- see settings_file.h.

#include "settings_file.h"

#include <windows.h>
#include <cstring>

namespace ddc {
namespace {

const char kFreshIni[] = R"INI(; DD Co-op settings.
; You normally never edit this file: the in-game panel (F9, then Connection)
; writes these for you.
; Keep this file when you update the mod. Hosts know you by it, and it holds
; the places of the players you host.

[net]
; The port the host listens on and the guest connects to (TCP).
port=27351
; The host's address, as typed into "Join a game".
host_ip=127.0.0.1
; The session password (panel: Password / New code). Every player needs the
; host's. Stored here in plain text: never use a password you use elsewhere.
password=

[coop]
; The game never hosts or joins by itself: press Host or Join in the panel (F9)
; each time you play co-op.
; Size of the second window for Splitscreen.
width=1280
height=720

[log]
; 1 = a window showing the co-op log opens with the game (it closes with the
; game). 0 = no window; the log is still saved to ddcoop-*.log next to the game.
window=1
)INI";

} // namespace

long MakeSettingsFile() {
    char ini[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, ini, sizeof(ini));
    char* slash = strrchr(ini, '\\');
    if (slash) slash[1] = '\0';
    strncat_s(ini, sizeof(ini), "ddcoop.ini", _TRUNCATE);

    // CREATE_NEW: an existing file is never opened for writing, also not when two games start
    // from this folder at once.
    HANDLE f = CreateFileA(ini, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        return e == ERROR_FILE_EXISTS ? 0 : -static_cast<long>(e);
    }
    char text[2 * sizeof(kFreshIni)];
    DWORD n = 0, wrote = 0;
    for (const char* p = kFreshIni; *p; ++p) {
        if (*p == '\n') text[n++] = '\r';
        text[n++] = *p;
    }
    const BOOL ok = WriteFile(f, text, n, &wrote, nullptr);
    const DWORD e = GetLastError();
    CloseHandle(f);
    return ok && wrote == n ? 1 : -static_cast<long>(ok ? ERROR_DISK_FULL : e);
}

} // namespace ddc
