// player_places.cpp -- see player_places.h.

#include "player_places.h"

#include <windows.h>
#include <cstdio>
#include <cstring>

#include "ini_gate.h"
#include "log.h"
#include "net.h"
#include "player_names.h"
#include "seats.h"

namespace ddc {
namespace {

struct Place {
    bool kept = false;
    uint8_t key[kPlayerKeyLen] = {};
    char name[kPlayerNameLen] = {};
};
Place g_places[kMaxPlayers];          // [0], the host's own, stays empty
constexpr const char* kSection = "players";

const char* IniPath() {
    static char path[MAX_PATH] = {};
    if (!path[0]) {
        GetModuleFileNameA(nullptr, path, sizeof(path));
        char* slash = strrchr(path, '\\');
        if (slash) slash[1] = '\0';
        strcat_s(path, "ddcoop.ini");
    }
    return path;
}

void Write(const char* key, const char* text) {
    if (WritePrivateProfileStringA(kSection, key, text, IniPath())) return;
    static bool said = false;
    if (said) return;
    said = true;
    Logf("places: could not write to ddcoop.ini (Windows error %lu) -- after a restart of this game the "
         "players are numbered in the order they join", GetLastError());
}

void Load() {
    static bool loaded = false;
    if (loaded) return;
    loaded = true;
    for (int p = 1; p < kMaxPlayers; ++p) {
        char field[16], text[2 * kPlayerKeyLen + 1] = {};
        sprintf_s(field, "place%d", p + 1);
        DdcIniStr(kSection, field, "", text, sizeof(text), IniPath());
        if (strlen(text) != 2 * kPlayerKeyLen) continue;
        Place& a = g_places[p];
        a.kept = true;
        for (int i = 0; i < kPlayerKeyLen; ++i) {
            unsigned byte = 0;
            if (sscanf_s(text + 2 * i, "%2x", &byte) != 1) a.kept = false;
            a.key[i] = static_cast<uint8_t>(byte);
        }
        sprintf_s(field, "name%d", p + 1);
        DdcIniStr(kSection, field, "", a.name, sizeof(a.name), IniPath());
        if (a.kept) Logf("places: %s's place is kept for the player who had it", PlayerName(static_cast<uint8_t>(p)));
    }
}

void Save(uint8_t p) {
    char field[16], text[2 * kPlayerKeyLen + 1] = {};
    for (int i = 0; i < kPlayerKeyLen; ++i) sprintf_s(text + 2 * i, 3, "%02x", g_places[p].key[i]);
    sprintf_s(field, "place%d", p + 1);
    Write(field, g_places[p].kept ? text : nullptr);          // nullptr removes the line
    sprintf_s(field, "name%d", p + 1);
    Write(field, g_places[p].kept && g_places[p].name[0] ? g_places[p].name : nullptr);
}

} // namespace

uint8_t PlaceOf(const uint8_t* key) {
    Load();
    for (uint8_t p = 1; p < kMaxPlayers; ++p) {
        if (g_places[p].kept && !memcmp(g_places[p].key, key, kPlayerKeyLen)) return p;
    }
    return 0;
}

uint8_t NewPlace(const uint8_t* key) {
    Load();
    for (uint8_t p = 1; p < kMaxPlayers; ++p) {
        if (g_places[p].kept) continue;
        g_places[p] = Place{};
        g_places[p].kept = true;
        memcpy(g_places[p].key, key, kPlayerKeyLen);
        Save(p);
        return p;
    }
    return 0;
}

bool PlaceKept(uint8_t player) {
    Load();
    return player < kMaxPlayers && g_places[player].kept;
}

void FreePlace(uint8_t player) {
    if (!PlaceKept(player) || NetPlayerConnected(player)) return;
    g_places[player] = Place{};
    Save(player);
    Logf("places: the host freed %s's place -- the next new player gets it", PlayerName(player));
}

const char* PlaceName(uint8_t player) {
    return PlaceKept(player) ? g_places[player].name : "";
}

void NotePlaceName(uint8_t player, const char* name) {
    if (!PlaceKept(player) || !strcmp(g_places[player].name, name)) return;
    strncpy_s(g_places[player].name, name, _TRUNCATE);
    Save(player);
}

void ReadKeptHeroes(char* out, size_t cap) {
    DdcIniStr(kSection, "heroes", "", out, static_cast<DWORD>(cap), IniPath());
}

void KeepHeroes(const char* line) {
    static char written[256] = {};
    if (!strcmp(written, line)) return;
    strcpy_s(written, line);
    Write("heroes", line);
}

} // namespace ddc
