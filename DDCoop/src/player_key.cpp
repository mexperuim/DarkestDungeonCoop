// player_key.cpp -- see player_key.h.

#include "player_key.h"

#include <windows.h>
#include <cstdio>
#include <cstring>

#include "ini_gate.h"
#include "log.h"
#include "net_auth.h"
#include "seats.h"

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

// Two games running from one folder are two players: the first is 0, the next 1. Each holds a
// name for as long as it runs, so the second is the same player again on another day -- the host
// keeps a place for every player it has met. Asked again on every connection, so a game that took
// over from one that was still closing is the player itself from its next connection on.
int NumberInThisFolder(const uint8_t own[32]) {
    static HANDLE held = nullptr;
    static int number = kMaxPlayers;
#ifdef DDCOOP_DEV
    char ini[MAX_PATH] = {};
    IniPath(ini, sizeof(ini));
    if (DdcIniInt("diag", "test_same_player", 0, ini)) return 0;   // stands in for a dead link's player
#endif
    uint8_t hash[32];
    const uint8_t none[32] = {};
    AuthProof(own, "running|", none, none, hash);
    for (int k = 0; k < number; ++k) {
        char name[64] = "Local\\DDCoopPlayer-";
        for (int i = 0; i < 8; ++i) {
            char two[3];
            sprintf_s(two, "%02x", hash[i]);
            strcat_s(name, two);
        }
        char tail[8];
        sprintf_s(tail, "-%d", k);
        strcat_s(name, tail);
        HANDLE h = CreateMutexA(nullptr, FALSE, name);
        const bool taken = GetLastError() == ERROR_ALREADY_EXISTS;
        if (h && !taken) {
            if (held) CloseHandle(held);
            held = h;
            number = k;
            break;
        }
        if (h) CloseHandle(h);
    }
    return number;
}

} // namespace

void HostNumber(uint8_t* out) {
    const uint8_t none[32] = {};
    uint8_t full[32];
    AuthProof(OwnNumber(), "host|", none, none, full);
    memcpy(out, full, kPlayerKeyLen);
}

void MakePlayerKey(const uint8_t* host_number, uint8_t* out) {
    uint8_t host[32] = {};
    memcpy(host, host_number, kPlayerKeyLen);
    const uint8_t* own = OwnNumber();
    uint8_t pc[32] = {};
    char name[MAX_COMPUTERNAME_LENGTH + 1] = {};
    DWORD n = sizeof(name);
    GetComputerNameA(name, &n);
    memcpy(pc, name, strnlen(name, sizeof(name)));      // at most 15 characters
    pc[20] = static_cast<uint8_t>(NumberInThisFolder(own));
    uint8_t full[32];
    AuthProof(own, "player|", host, pc, full);
    memcpy(out, full, kPlayerKeyLen);
}

} // namespace ddc
