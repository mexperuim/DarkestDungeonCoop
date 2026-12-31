// player_key.cpp -- see player_key.h.

#include "player_key.h"

#include <windows.h>
#include <cstdio>
#include <cstring>

#include "ini_gate.h"
#include "log.h"
#include "net_auth.h"

namespace ddc {
namespace {

constexpr size_t kOwnLen = 16;

void IniPath(char* out, size_t n) {
    GetModuleFileNameA(nullptr, out, static_cast<DWORD>(n));
    char* slash = strrchr(out, '\\');
    if (slash) slash[1] = '\0';
    strncat_s(out, n, "ddcoop.ini", _TRUNCATE);
}

bool FromHex(const char* text, uint8_t out[kOwnLen]) {
    if (strlen(text) != 2 * kOwnLen) return false;
    for (size_t i = 0; i < kOwnLen; ++i) {
        unsigned byte = 0;
        if (sscanf_s(text + 2 * i, "%2x", &byte) != 1) return false;
        out[i] = static_cast<uint8_t>(byte);
    }
    return true;
}

// This install's own random number, made the first time it joins a game.
const uint8_t* OwnNumber() {
    static uint8_t own[32] = {};         // the rest stays zero: AuthProof takes 32 bytes
    static bool loaded = false;
    if (loaded) return own;
    loaded = true;
    char ini[MAX_PATH] = {}, text[2 * kOwnLen + 1] = {};
    IniPath(ini, sizeof(ini));
    DdcIniStr("net", "player_key", "", text, sizeof(text), ini);
    if (FromHex(text, own)) return own;
    AuthRandom(own, kOwnLen);
    for (size_t i = 0; i < kOwnLen; ++i) sprintf_s(text + 2 * i, 3, "%02x", own[i]);
    if (!WritePrivateProfileStringA("net", "player_key", text, ini)) {
        Logf("net: could not write to ddcoop.ini (Windows error %lu) -- the host will not know this game "
             "again after a restart", GetLastError());
    }
    return own;
}

// Two games running from one folder are two players. The first holds this name for as long as
// it runs; asked again on every connection, so a game that took over from one that was still
// closing is the player itself from its next connection on.
bool FirstFromThisFolder(const uint8_t own[32]) {
    static HANDLE held = nullptr;
    if (held) return true;
#ifdef DDCOOP_DEV
    char ini[MAX_PATH] = {};
    IniPath(ini, sizeof(ini));
    if (DdcIniInt("diag", "test_same_player", 0, ini)) return true;   // stands in for a dead link's player
#endif
    uint8_t hash[32];
    const uint8_t none[32] = {};
    AuthProof(own, "running|", none, none, hash);
    char name[64] = "Local\\DDCoopPlayer-";
    for (int i = 0; i < 8; ++i) {
        char two[3];
        sprintf_s(two, "%02x", hash[i]);
        strcat_s(name, two);
    }
    HANDLE h = CreateMutexA(nullptr, FALSE, name);
    if (h && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(h);
        return false;
    }
    held = h;
    return true;
}

} // namespace

void MakePlayerKey(const uint8_t host_salt[32], uint8_t out[kPlayerKeyLen]) {
    const uint8_t* own = OwnNumber();
    uint8_t pc[32] = {};
    char name[MAX_COMPUTERNAME_LENGTH + 1] = {};
    DWORD n = sizeof(name);
    GetComputerNameA(name, &n);
    memcpy(pc, name, strnlen(name, sizeof(name)));      // at most 15 characters
    if (!FirstFromThisFolder(own)) {
        const DWORD pid = GetCurrentProcessId();
        memcpy(pc + 20, &pid, sizeof(pid));
    }
    uint8_t full[32];
    AuthProof(own, "player|", host_salt, pc, full);
    memcpy(out, full, kPlayerKeyLen);
}

} // namespace ddc
