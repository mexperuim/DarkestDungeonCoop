// ini_gate.cpp -- see ini_gate.h.

#include "ini_gate.h"

#include <cstring>

namespace {

#ifdef DDCOOP_DEV
// Found by tools\make_release.py, which will not package a build that has it.
const char kDevMarker[] = "DDCOOP_DEVELOPER_TOOLS_BUILD";
#else
bool Is(const char* a, const char* b) { return _stricmp(a, b) == 0; }

bool Listened(const char* section, const char* key) {
    if (!section || !key) return true;
    if (Is(section, "diag") || Is(section, "experiment") || Is(section, "probe")) return false;
    if (Is(section, "net")) return Is(key, "port") || Is(key, "host_ip") || Is(key, "password") ||
                                         Is(key, "invite_code") || Is(key, "player_key");
    if (Is(section, "coop")) {
        return Is(key, "teams") || Is(key, "width") || Is(key, "height") ||
               Is(key, "player_name") || Is(key, "guest_camp") || Is(key, "guest_props");
    }
    return true;        // [ui], and the sections of the mod's other files
}
#endif

} // namespace

bool DdcDevBuild() {
#ifdef DDCOOP_DEV
    return kDevMarker[0] != 0;
#else
    return false;
#endif
}

UINT DdcIniInt(LPCSTR section, LPCSTR key, INT fallback, LPCSTR file) {
#ifndef DDCOOP_DEV
    if (!Listened(section, key)) return static_cast<UINT>(fallback);
#endif
    return GetPrivateProfileIntA(section, key, fallback, file);
}

DWORD DdcIniStr(LPCSTR section, LPCSTR key, LPCSTR fallback, LPSTR out, DWORD cap, LPCSTR file) {
#ifndef DDCOOP_DEV
    if (!Listened(section, key)) {
        if (!out || !cap) return 0;
        strncpy_s(out, cap, fallback ? fallback : "", _TRUNCATE);
        return static_cast<DWORD>(strlen(out));
    }
#endif
    return GetPrivateProfileStringA(section, key, fallback, out, cap, file);
}

void DdcReadPassword(LPSTR out, DWORD cap, LPCSTR file) {
    if (!out || !cap) return;
    DdcIniStr("net", "password", "", out, cap, file);
    char test[64] = {};
    if (DdcIniStr("diag", "test_password", "", test, sizeof(test), file) && test[0]) {
        strncpy_s(out, cap, test, _TRUNCATE);   // [diag]: never read by a release build
    }
    SecureZeroMemory(test, sizeof(test));
}

