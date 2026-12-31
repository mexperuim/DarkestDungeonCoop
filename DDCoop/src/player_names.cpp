// player_names.cpp -- see player_names.h.

#include "player_names.h"

#include <windows.h>
#include <cstring>

#include "ini_gate.h"
#include "net.h"
#include "player_places.h"
#include "seats.h"

namespace ddc {
namespace {

char g_names[kMaxPlayers][kPlayerNameLen] = {};
char g_mine[kPlayerNameLen] = {};
bool g_loaded = false;

void IniPath(char* out, size_t n) {
    GetModuleFileNameA(nullptr, out, static_cast<DWORD>(n));
    char* slash = strrchr(out, '\\');
    if (slash) slash[1] = '\0';
    strncat_s(out, n, "ddcoop.ini", _TRUNCATE);
}

// Printable characters only, trimmed, at most 16 of them.
void Clean(const char* in, char out[kPlayerNameLen]) {
    char tmp[kPlayerNameLen] = {};
    int n = 0;
    for (const char* c = in; c && *c && n < 16; ++c) {
        if (*c >= 0x20 && *c <= 0x7E) tmp[n++] = *c;
    }
    int b = 0;
    while (tmp[b] == ' ') ++b;
    int e = n;
    while (e > b && tmp[e - 1] == ' ') --e;
    memset(out, 0, kPlayerNameLen);
    if (e > b) memcpy(out, tmp + b, static_cast<size_t>(e - b));
}

void Load() {
    if (g_loaded) return;
    g_loaded = true;
    char ini[MAX_PATH] = {}, raw[64] = {};
    IniPath(ini, sizeof(ini));
    DdcIniStr("coop", "player_name", "", raw, sizeof(raw), ini);
    Clean(raw, g_mine);
}

// Host: everyone's names, its own included, to every guest.
void Broadcast() {
    if (CurrentRole() != Role::Host) return;
    Load();
    PlayerNamesMsg m{};
    memcpy(m.names, g_names, sizeof(m.names));
    memcpy(m.names[0], g_mine, kPlayerNameLen);
    SendPlayerNames(m);
}

void SendMine() {
    if (CurrentRole() != Role::Guest || !NetPeerConnected()) return;
    Load();
    PlayerNameMsg m{};
    m.player = MyPlayer();
    memcpy(m.name, g_mine, kPlayerNameLen);
    SendPlayerName(m);
}

} // namespace

const char* DisplayName(uint8_t seat) {
    Load();
    if (seat < kMaxPlayers) {
        if (seat == MyPlayer() && CurrentRole() != Role::None && g_mine[0]) return g_mine;
        if (seat != MyPlayer() && g_names[seat][0]) return g_names[seat];
        if (CurrentRole() == Role::Host && PlaceName(seat)[0]) return PlaceName(seat);   // away
    }
    return PlayerName(seat);
}

const char* MyChosenName() {
    Load();
    return g_mine;
}

void SetMyName(const char* name) {
    Load();
    char clean[kPlayerNameLen] = {};
    Clean(name, clean);
    if (strcmp(clean, g_mine) == 0) return;
    memcpy(g_mine, clean, sizeof(g_mine));
    char ini[MAX_PATH] = {};
    IniPath(ini, sizeof(ini));
    WritePrivateProfileStringA("coop", "player_name", g_mine, ini);
    if (CurrentRole() == Role::Host) Broadcast();
    else SendMine();
}

void NamesOnAssigned() { SendMine(); }

void NamesOnPlayerConnected() { Broadcast(); }

void NamesOnPlayerLeft(uint8_t player) {
    if (player >= kMaxPlayers || !g_names[player][0]) return;
    g_names[player][0] = '\0';
    Broadcast();
}

void OnPeerPlayerName(uint8_t player, const char* name) {
    if (CurrentRole() != Role::Host || player == 0 || player >= kMaxPlayers) return;
    Clean(name, g_names[player]);
    NotePlaceName(player, g_names[player]);
    Broadcast();
}

void OnPeerPlayerNames(const char names[kMaxPlayers][kPlayerNameLen]) {
    if (CurrentRole() != Role::Guest) return;
    for (int p = 0; p < kMaxPlayers; ++p) Clean(names[p], g_names[p]);
}

} // namespace ddc
