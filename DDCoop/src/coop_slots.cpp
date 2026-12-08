// coop_slots.cpp -- the co-op save folder and who owns each slot in it.

#define _CRT_RAND_S
#include "coop_slots.h"
#include "ini_gate.h"

#include <windows.h>
#include <shlobj.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "crashinfo.h"
#include "log.h"
#include "movement.h"
#include "save_isolation.h"

namespace ddc {
namespace {

char g_guest_status[200] = "";

// See coop_slots.h, "SAVE AREAS".
constexpr int kMaxAreas = 16;
int g_area = 0;                 // 0 = the hosted campaigns
bool g_area_late = false;
HANDLE g_area_lock = nullptr;
HANDLE g_slot_lock = nullptr;
int g_slot_locked = -1;
int g_blocked_slot = -1;        // a campaign another running game has open
char g_save_problem[260] = "";

bool DocumentsDarkest(char* out, size_t cap) {
    char docs[MAX_PATH] = {};
    // The same folder the game asks Windows for, so a Documents folder moved to
    // OneDrive or another drive is followed rather than guessed.
    if (FAILED(SHGetFolderPathA(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, docs))) {
        const DWORD n = GetEnvironmentVariableA("USERPROFILE", docs, sizeof(docs));
        if (n == 0 || n >= sizeof(docs)) return false;
        strcat_s(docs, "\\Documents");
    }
    sprintf_s(out, cap, "%s\\Darkest", docs);
    return true;
}

void SlotsIni(char* out, size_t cap) {
    char root[MAX_PATH] = {};
    CoopRoot(root, sizeof(root));
    sprintf_s(out, cap, "%s\\ddcoop_slots.ini", root);
}

void Section(int slot, char* out, size_t cap) { sprintf_s(out, cap, "slot_%d", slot); }

uint64_t ReadId(int slot, const char* key) {
    char ini[MAX_PATH] = {}, sec[16] = {}, v[32] = {};
    SlotsIni(ini, sizeof(ini));
    Section(slot, sec, sizeof(sec));
    DdcIniStr(sec, key, "", v, sizeof(v), ini);
    return v[0] ? _strtoui64(v, nullptr, 16) : 0;
}

void ReadStr(int slot, const char* key, char* out, size_t cap) {
    char ini[MAX_PATH] = {}, sec[16] = {};
    SlotsIni(ini, sizeof(ini));
    Section(slot, sec, sizeof(sec));
    DdcIniStr(sec, key, "", out, static_cast<DWORD>(cap), ini);
}

void WriteKey(int slot, const char* key, const char* value) {
    char ini[MAX_PATH] = {}, sec[16] = {};
    SlotsIni(ini, sizeof(ini));
    Section(slot, sec, sizeof(sec));
    WritePrivateProfileStringA(sec, key, value, ini);
}

void WriteId(int slot, const char* key, uint64_t id) {
    char v[32] = {};
    if (id) sprintf_s(v, sizeof(v), "%016llX", static_cast<unsigned long long>(id));
    WriteKey(slot, key, id ? v : nullptr);
}

uint64_t NewId() {
    uint64_t id = 0;
    unsigned a = 0, b = 0;
    rand_s(&a);
    rand_s(&b);
    id = (static_cast<uint64_t>(a) << 32) | b;
    return id ? id : 1;
}

bool HasJson(const char* dir) {
    char pattern[MAX_PATH] = {};
    sprintf_s(pattern, sizeof(pattern), "%s\\*.json", dir);
    WIN32_FIND_DATAA fd{};
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    bool any = false;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) { any = true; break; }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return any;
}

bool SteamPath(char* out, size_t cap) {
    HKEY k = nullptr;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, "Software\\Valve\\Steam", 0, KEY_READ, &k) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0, n = static_cast<DWORD>(cap);
    const LONG r = RegQueryValueExA(k, "SteamPath", nullptr, &type,
                                    reinterpret_cast<BYTE*>(out), &n);
    RegCloseKey(k);
    if (r != ERROR_SUCCESS || type != REG_SZ || !out[0]) return false;
    for (char* c = out; *c; ++c) if (*c == '/') *c = '\\';
    return true;
}

void AddSources(const char* root, const char* where, ImportSource* out, int max, int* n) {
    for (int s = 0; s < kCoopSlots && *n < max; ++s) {
        char dir[MAX_PATH] = {}, game[MAX_PATH] = {};
        sprintf_s(dir, sizeof(dir), "%s\\profile_%d", root, s);
        sprintf_s(game, sizeof(game), "%s\\persist.game.json", dir);
        if (GetFileAttributesA(game) == INVALID_FILE_ATTRIBUTES) continue;
        ImportSource& src = out[(*n)++];
        memset(&src, 0, sizeof(src));
        strcpy_s(src.path, dir);
        strcpy_s(src.where, where);
        src.slot = s;
        if (!ReadEstateName(dir, src.estate, sizeof(src.estate))) {
            strcpy_s(src.estate, "(unnamed)");
        }
    }
}

} // namespace

bool NormalRoot(char* out, size_t cap) { return DocumentsDarkest(out, cap); }

bool CoopBaseRoot(char* out, size_t cap) {
    char base[MAX_PATH] = {};
    if (!DocumentsDarkest(base, sizeof(base))) return false;
    CreateDirectoryA(base, nullptr);
    sprintf_s(out, cap, "%s\\DDCoop", base);
    CreateDirectoryA(out, nullptr);
    return true;
}

bool CoopRoot(char* out, size_t cap) {
    if (!CoopBaseRoot(out, cap)) return false;
    if (g_area <= 0) return true;
    strcat_s(out, cap, "\\joined");
    CreateDirectoryA(out, nullptr);
    char k[16] = {};
    sprintf_s(k, sizeof(k), "\\%d", g_area);
    strcat_s(out, cap, k);
    CreateDirectoryA(out, nullptr);
    return true;
}

namespace {

// A named kernel object is the lock: it exists exactly as long as some running
// game holds it, so a game that crashes or is killed leaves nothing behind to
// clean up -- which a lock FILE would.
bool ClaimArea(int k, bool must_be_free) {
    char name[64] = {};
    sprintf_s(name, sizeof(name), "Local\\DDCoopJoined_%d", k);
    HANDLE h = CreateMutexA(nullptr, FALSE, name);
    if (!h) return false;
    if (must_be_free && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(h);
        return false;
    }
    if (g_area_lock) CloseHandle(g_area_lock);
    g_area_lock = h;
    g_area = k;
    wchar_t sub[64] = {};
    swprintf_s(sub, 64, L"DDCoop\\joined\\%d", k);
    SetSaveArea(sub);
    // A copy of this game that restarts itself (the join does, once) hands its
    // folder to the new copy.
    char v[16] = {};
    sprintf_s(v, sizeof(v), "%d", k);
    SetEnvironmentVariableA("DD_COOP_JOINED", v);
    return true;
}

bool ClaimAnyArea() {
    char v[16] = {};
    if (GetEnvironmentVariableA("DD_COOP_JOINED", v, sizeof(v)) && v[0]) {
        const int k = atoi(v);
        // Handed down by the copy that restarted: it still holds the lock for the
        // few milliseconds it has left, so "already exists" is expected here.
        if (k >= 1 && k <= kMaxAreas && ClaimArea(k, false)) return true;
    }
    for (int k = 1; k <= kMaxAreas; ++k) {
        if (ClaimArea(k, true)) return true;
    }
    return false;
}

void LeaveArea() {
    if (g_area_lock) CloseHandle(g_area_lock);
    g_area_lock = nullptr;
    g_area = 0;
    g_area_late = false;
    SetSaveArea(L"DDCoop");
    SetEnvironmentVariableA("DD_COOP_JOINED", nullptr);
}

} // namespace

void SaveAreaAtStartup() {
    char role[16] = {};
    if (!GetEnvironmentVariableA("DD_COOP_ROLE", role, sizeof(role))) return;
    if (_stricmp(role, "guest") != 0) {
        SetEnvironmentVariableA("DD_COOP_JOINED", nullptr);
        return;
    }
    ClaimAnyArea();
    g_area_late = false;
}

void SaveAreaOnRole(bool guest) {
    if (!SaveRedirectOn()) return;
    if (guest) {
        if (g_area > 0) return;
        if (ClaimAnyArea()) {
            g_area_late = true;
            Logf("co-op saves: this game has joined, so its campaigns are now in "
                 "DDCoop\\joined\\%d -- a folder of its own, apart from the campaigns this PC "
                 "hosts and from any other game on this PC", g_area);
        } else {
            SetSaveProblem("Too many games on this PC have joined at once: no save folder is "
                           "free for this one. Close another copy of the game and press Join "
                           "again.");
            Logf("co-op saves: no joined-games folder is free (%d are in use)", kMaxAreas);
        }
        return;
    }
    if (g_area <= 0) return;
    if (g_area_late) {
        // Its menu still describes the hosted campaigns: simply go back to them.
        Logf("co-op saves: hosting again -- back to the campaigns this PC hosts");
        LeaveArea();
        return;
    }
    // Started as a guest: the menu on screen lists the joined-games folder, and
    // loading a hosted campaign through that list is how a save gets damaged.
    SetEnvironmentVariableA("DD_COOP_JOINED", nullptr);
    RestartGame("this game was started to join and now hosts", 4000);
}

int GuestSaveArea() { return g_area; }
bool GuestSaveAreaAdoptedLate() { return g_area > 0 && g_area_late; }

void SetSaveProblem(const char* text) {
    strncpy_s(g_save_problem, text ? text : "", _TRUNCATE);
}
const char* SaveProblem() { return g_save_problem; }

void SaveSlotOnLoad(int slot) {
    if (slot < 0 || slot >= kCoopSlots) return;
    if (g_slot_lock && g_slot_locked == slot) return;
    char name[64] = {};
    sprintf_s(name, sizeof(name), "Local\\DDCoopSlot_%d_%d", g_area, slot);
    HANDLE h = CreateMutexA(nullptr, FALSE, name);
    if (h && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(h);
        // Still theirs: asked again at every change of screen, so this game gets
        // the campaign the moment the other one lets go -- and until then the
        // refusal is never lifted, not even for the instant of asking.
        if (g_blocked_slot == slot) return;
        if (g_slot_lock) CloseHandle(g_slot_lock);
        g_slot_lock = nullptr;
        g_slot_locked = -1;
        g_blocked_slot = slot;
        SetSaveWriteBlock(slot);
        char text[260] = {};
        sprintf_s(text, sizeof(text),
                  "This campaign (co-op slot %d) is already open in another game window on "
                  "this PC. Nothing this window does is saved, so the campaign cannot be "
                  "damaged. Close this window, or go back to the main menu.", slot + 1);
        SetSaveProblem(text);
        Logf("co-op saves: slot %d is open in ANOTHER running game on this PC -- this game "
             "may read it, and every write to it is refused", slot);
        return;
    }
    if (g_slot_lock) CloseHandle(g_slot_lock);
    g_slot_lock = h;
    g_slot_locked = slot;
    if (g_blocked_slot >= 0) SetSaveProblem("");
    g_blocked_slot = -1;
    SetSaveWriteBlock(-1);
    Logf("co-op saves: this game has co-op slot %d to itself", slot);
}

void SaveSlotOnMenu() {
    if (SaveWritesBlocked()) {
        static unsigned long reported = 0;
        if (SaveWritesBlocked() != reported) {
            reported = SaveWritesBlocked();
            Logf("co-op saves: %lu write(s) to a campaign open in another game were refused "
                 "so far", reported);
        }
    }
    if (g_slot_lock) CloseHandle(g_slot_lock);
    g_slot_lock = nullptr;
    g_slot_locked = -1;
    if (g_blocked_slot >= 0) SetSaveProblem("");
    g_blocked_slot = -1;
    SetSaveWriteBlock(-1);
}

bool CoopSlotDir(int slot, char* out, size_t cap) {
    if (slot < 0 || slot >= kCoopSlots) return false;
    char root[MAX_PATH] = {};
    if (!CoopRoot(root, sizeof(root))) return false;
    sprintf_s(out, cap, "%s\\profile_%d", root, slot);
    return true;
}

// The game's own test: a slot holds a campaign when persist.game.json exists.
// Deleting a campaign in the game's menu removes that file but can leave other
// save files behind, and counting those made a slot the game shows as EMPTY
// look occupied here -- a slot nobody could use.
bool CoopSlotHasCampaign(int slot) {
    char dir[MAX_PATH] = {};
    if (!CoopSlotDir(slot, dir, sizeof(dir))) return false;
    char game[MAX_PATH] = {};
    sprintf_s(game, sizeof(game), "%s\\persist.game.json", dir);
    return GetFileAttributesA(game) != INVALID_FILE_ATTRIBUTES;
}

// Darkest saves are a binary json: a field is its name, NUL, then (aligned) an
// int32 length and that many bytes of string including the NUL. Rather than
// rebuild the alignment rules, look just past the name for the first
// length-prefixed printable string.
bool ReadEstateName(const char* profile_dir, char* out, size_t cap) {
    out[0] = 0;
    char path[MAX_PATH] = {};
    sprintf_s(path, sizeof(path), "%s\\persist.game.json", profile_dir);
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    std::vector<char> b(256 * 1024);
    DWORD got = 0;
    ReadFile(f, b.data(), static_cast<DWORD>(b.size()), &got, nullptr);
    CloseHandle(f);
    b.resize(got);
    static const char kKey[] = "estatename";
    for (size_t i = 0; i + sizeof(kKey) + 8 < b.size(); ++i) {
        if (memcmp(b.data() + i, kKey, sizeof(kKey)) != 0) continue;   // includes the NUL
        const size_t from = i + sizeof(kKey);
        for (size_t p = from; p < from + 8 && p + 4 < b.size(); ++p) {
            int32_t len = 0;
            memcpy(&len, b.data() + p, 4);
            if (len < 2 || len > 64 || p + 4 + static_cast<size_t>(len) > b.size()) continue;
            const char* s = b.data() + p + 4;
            if (s[len - 1] != 0) continue;
            bool printable = true;
            for (int k = 0; k < len - 1; ++k) {
                if (static_cast<unsigned char>(s[k]) < 0x20) { printable = false; break; }
            }
            if (!printable) continue;
            strncpy_s(out, cap, s, _TRUNCATE);
            return true;
        }
        break;
    }
    return false;
}

uint64_t HostCampaignId(int slot, char* estate, size_t cap) {
    char dir[MAX_PATH] = {};
    char name[64] = {};
    if (estate && cap) estate[0] = 0;
    if (!CoopSlotDir(slot, dir, sizeof(dir)) || !HasJson(dir)) {
        WriteId(slot, "host_id", 0);
        WriteKey(slot, "host_estate", nullptr);
        return 0;
    }
    ReadEstateName(dir, name, sizeof(name));
    if (estate && cap) strncpy_s(estate, cap, name, _TRUNCATE);

    char have[64] = {};
    ReadStr(slot, "host_estate", have, sizeof(have));
    uint64_t id = ReadId(slot, "host_id");
    if (id && strcmp(have, name) == 0) return id;

    // A new campaign in this slot, or the first time it is hosted. A slot this
    // PC hosts is no longer anybody else's copy: forget that, so joining the
    // original host later cannot overwrite what was played here.
    id = NewId();
    WriteId(slot, "host_id", id);
    WriteKey(slot, "host_estate", name);
    WriteId(slot, "guest_id", 0);
    WriteKey(slot, "guest_label", nullptr);
    Logf("co-op saves: slot %d (\"%s\") is hosted as campaign %016llX", slot, name,
         static_cast<unsigned long long>(id));
    return id;
}

int ChooseGuestSlot(uint64_t id, int exclude, bool* reused, int preferred) {
    if (reused) *reused = false;
    if (!id) return -1;
    if (preferred >= 0 && preferred < kCoopSlots && preferred != exclude) {
        const bool mine = ReadId(preferred, "guest_id") == id && !ReadId(preferred, "host_id");
        if (mine || !CoopSlotHasCampaign(preferred)) {
            if (reused) *reused = mine;
            return preferred;
        }
    }
    for (int s = 0; s < kCoopSlots; ++s) {
        if (s == exclude) continue;
        if (ReadId(s, "guest_id") == id && !ReadId(s, "host_id")) {
            if (reused) *reused = true;
            return s;
        }
    }
    for (int s = 0; s < kCoopSlots; ++s) {
        if (s == exclude || CoopSlotHasCampaign(s)) continue;
        return s;
    }
    // A JOINED GAME NEVER RUNS OUT OF SLOTS. Its folder holds nothing but copies
    // of other players' campaigns, each sent again whenever that player is joined;
    // the one that has gone longest without being played makes room. (A game with
    // no folder of its own keeps the old rule: refuse, and say so.)
    if (g_area > 0) {
        int oldest = -1;
        ULONGLONG oldest_time = ~0ull;
        for (int s = 0; s < kCoopSlots; ++s) {
            if (s == exclude || ReadId(s, "host_id")) continue;
            char dir[MAX_PATH] = {}, game[MAX_PATH] = {};
            if (!CoopSlotDir(s, dir, sizeof(dir))) continue;
            sprintf_s(game, sizeof(game), "%s\\persist.game.json", dir);
            WIN32_FILE_ATTRIBUTE_DATA fa{};
            if (!GetFileAttributesExA(game, GetFileExInfoStandard, &fa)) continue;
            ULARGE_INTEGER t{};
            t.LowPart = fa.ftLastWriteTime.dwLowDateTime;
            t.HighPart = fa.ftLastWriteTime.dwHighDateTime;
            if (t.QuadPart < oldest_time) { oldest_time = t.QuadPart; oldest = s; }
        }
        if (oldest >= 0) {
            char label[64] = {};
            ReadStr(oldest, "guest_label", label, sizeof(label));
            Logf("co-op saves: all %d joined-game slots are in use -- the copy played longest "
                 "ago (\"%s\", slot %d) makes room for this campaign", kCoopSlots,
                 label[0] ? label : "?", oldest);
            return oldest;
        }
    }
    return -1;
}

void TagGuestSlot(int slot, uint64_t id, const char* label) {
    WriteId(slot, "guest_id", id);
    WriteKey(slot, "guest_label", label && label[0] ? label : "(unnamed)");
    WriteId(slot, "host_id", 0);
    WriteKey(slot, "host_estate", nullptr);
}

void DescribeCoopSlot(int slot, CoopSlotInfo* out) {
    memset(out, 0, sizeof(*out));
    char dir[MAX_PATH] = {};
    if (!CoopSlotDir(slot, dir, sizeof(dir))) return;
    out->has_campaign = HasJson(dir);
    if (out->has_campaign) ReadEstateName(dir, out->estate, sizeof(out->estate));
    out->hosted = ReadId(slot, "host_id") != 0;
    out->guest_copy = ReadId(slot, "guest_id") != 0;
    ReadStr(slot, "guest_label", out->label, sizeof(out->label));
}

int ListImportSources(ImportSource* out, int max) {
    // The whole point is to read the player's OWN saves, which the redirect
    // would otherwise turn into co-op paths.
    ScopedNoRedirect raw;
    int n = 0;
    char root[MAX_PATH] = {};
    if (NormalRoot(root, sizeof(root))) AddSources(root, "This PC", out, max, &n);

    // Campaigns received while joining someone: kept apart from the hosted ones,
    // and importing a copy is how to carry one on as this PC's own.
    char base[MAX_PATH] = {};
    if (CoopBaseRoot(base, sizeof(base))) {
        for (int k = 1; k <= kMaxAreas && n < max; ++k) {
            char joined[MAX_PATH] = {};
            sprintf_s(joined, sizeof(joined), "%s\\joined\\%d", base, k);
            if (GetFileAttributesA(joined) == INVALID_FILE_ATTRIBUTES) continue;
            AddSources(joined, "Joined game", out, max, &n);
        }
    }

    char steam[MAX_PATH] = {};
    if (SteamPath(steam, sizeof(steam))) {
        char pattern[MAX_PATH] = {};
        sprintf_s(pattern, sizeof(pattern), "%s\\userdata\\*", steam);
        WIN32_FIND_DATAA fd{};
        HANDLE h = FindFirstFileA(pattern, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') {
                    continue;
                }
                char remote[MAX_PATH] = {};
                sprintf_s(remote, sizeof(remote), "%s\\userdata\\%s\\262060\\remote", steam,
                          fd.cFileName);
                AddSources(remote, "Steam Cloud", out, max, &n);
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
    }
    return n;
}

int ImportCampaign(const ImportSource& src, char* why, size_t cap) {
    int slot = -1;
    for (int s = 0; s < kCoopSlots; ++s) {
        if (!CoopSlotHasCampaign(s)) { slot = s; break; }
    }
    if (slot < 0) {
        sprintf_s(why, cap, "No empty co-op slot. Delete a co-op campaign in the game's menu first.");
        return -1;
    }
    char dst[MAX_PATH] = {};
    CoopSlotDir(slot, dst, sizeof(dst));
    CreateDirectoryA(dst, nullptr);

    int copied = 0, failed = 0;
    {
        ScopedNoRedirect raw;
        char pattern[MAX_PATH] = {};
        sprintf_s(pattern, sizeof(pattern), "%s\\*.json", src.path);
        WIN32_FIND_DATAA fd{};
        HANDLE h = FindFirstFileA(pattern, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                char from[MAX_PATH] = {}, to[MAX_PATH] = {};
                sprintf_s(from, sizeof(from), "%s\\%s", src.path, fd.cFileName);
                sprintf_s(to, sizeof(to), "%s\\%s", dst, fd.cFileName);
                if (CopyFileA(from, to, TRUE)) ++copied; else ++failed;
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
    }
    if (!copied || failed) {
        // Leave no half campaign behind.
        char pattern[MAX_PATH] = {};
        sprintf_s(pattern, sizeof(pattern), "%s\\*.json", dst);
        WIN32_FIND_DATAA fd{};
        HANDLE h = FindFirstFileA(pattern, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                char p[MAX_PATH] = {};
                sprintf_s(p, sizeof(p), "%s\\%s", dst, fd.cFileName);
                DeleteFileA(p);
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
        sprintf_s(why, cap, "Copy failed (%d of %d files) -- nothing was imported.", copied,
                  copied + failed);
        return -1;
    }
    Logf("co-op saves: imported \"%s\" from %s profile_%d into co-op slot %d (%d files; "
         "the original is untouched)", src.estate, src.where, src.slot, slot, copied);
    sprintf_s(why, cap, "Imported \"%s\" into co-op slot %d.", src.estate, slot + 1);
    return slot;
}

namespace {

bool SavePointsRoot(char* out, size_t cap) {
    char root[MAX_PATH] = {};
    if (!CoopRoot(root, sizeof(root))) return false;
    sprintf_s(out, cap, "%s\\savepoints", root);
    CreateDirectoryA(out, nullptr);
    return true;
}

// A name that is safe as a folder: letters, digits, space, dash, underscore.
bool CleanName(const char* in, char* out, size_t cap) {
    size_t n = 0;
    for (const char* c = in; *c && n + 1 < cap && n < kSavePointNameLen - 1; ++c) {
        const char ch = *c;
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == ' ' || ch == '-' || ch == '_';
        if (ok) out[n++] = ch;
    }
    while (n && out[n - 1] == ' ') --n;     // no trailing space: Windows drops it
    out[n] = 0;
    return n > 0;
}

int CopyJson(const char* src, const char* dst, bool wipe_dst) {
    CreateDirectoryA(dst, nullptr);
    if (wipe_dst) {
        char pattern[MAX_PATH] = {};
        sprintf_s(pattern, sizeof(pattern), "%s\\*.json", dst);
        WIN32_FIND_DATAA fd{};
        HANDLE h = FindFirstFileA(pattern, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                char p[MAX_PATH] = {};
                sprintf_s(p, sizeof(p), "%s\\%s", dst, fd.cFileName);
                DeleteFileA(p);
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
    }
    int copied = 0;
    char pattern[MAX_PATH] = {};
    sprintf_s(pattern, sizeof(pattern), "%s\\*.json", src);
    WIN32_FIND_DATAA fd{};
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        char from[MAX_PATH] = {}, to[MAX_PATH] = {};
        sprintf_s(from, sizeof(from), "%s\\%s", src, fd.cFileName);
        sprintf_s(to, sizeof(to), "%s\\%s", dst, fd.cFileName);
        if (CopyFileA(from, to, FALSE)) ++copied;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return copied;
}

// A string value in a DSON save file: "key\0", padding to a 4-byte boundary,
// an int32 length, then that many bytes ending in '\0'. Seen in
// persist.game.json as raiddungeon -> "cove" and date_time -> "2026-09-12 23:14:10".
bool DsonString(const std::vector<char>& d, const char* key, char* out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = 0;
    const size_t klen = strlen(key) + 1;          // the key's own '\0' too
    for (size_t i = 0; i + klen + 4 <= d.size(); ++i) {
        if (memcmp(d.data() + i, key, klen) != 0) continue;
        const size_t after = i + klen;
        const size_t tries[2] = {(after + 3) & ~static_cast<size_t>(3), after};
        for (size_t p : tries) {
            if (p + 4 > d.size()) continue;
            int32_t len = 0;
            memcpy(&len, d.data() + p, 4);
            if (len < 1 || len > 96 || p + 4 + static_cast<size_t>(len) > d.size()) continue;
            if (d[p + 4 + len - 1] != '\0') continue;
            strncpy_s(out, cap, d.data() + p + 4, _TRUNCATE);
            return true;
        }
    }
    return false;
}

bool ReadGameFile(const char* dir, std::vector<char>* out) {
    char path[MAX_PATH] = {};
    sprintf_s(path, sizeof(path), "%s\\persist.game.json", dir);
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") != 0 || !f) return false;
    char buf[4096];
    size_t got = 0;
    while ((got = fread(buf, 1, sizeof(buf), f)) > 0) out->insert(out->end(), buf, buf + got);
    fclose(f);
    return !out->empty();
}

// "The Cove", "the Hamlet" -- where the campaign in `dir` was saved.
void SavedLocation(const std::vector<char>& d, char* out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    int in_raid = -1;
    for (size_t i = 0; i + 8 <= d.size(); ++i) {
        if (memcmp(d.data() + i, "inraid", 7) == 0) { in_raid = d[i + 7] ? 1 : 0; break; }
    }
    if (in_raid == 0) { strncpy_s(out, cap, "the Hamlet", _TRUNCATE); return; }
    char id[48] = {};
    if (!DsonString(d, "raiddungeon", id, sizeof(id)) || !id[0]) return;
    static const struct { const char* id; const char* name; } kNames[] = {
        {"weald", "The Weald"},     {"ruins", "The Ruins"},
        {"warrens", "The Warrens"}, {"cove", "The Cove"},
        {"darkestdungeon", "The Darkest Dungeon"},
        {"courtyard", "The Courtyard"}, {"farmstead", "The Farmstead"},
        {"town", "the Hamlet"},
    };
    for (const auto& n : kNames) {
        if (_stricmp(id, n.id) == 0) { strncpy_s(out, cap, n.name, _TRUNCATE); return; }
    }
    strncpy_s(out, cap, id, _TRUNCATE);
}

} // namespace

int ListSavePoints(char (*names)[kSavePointNameLen], int max) {
    char root[MAX_PATH] = {};
    if (!SavePointsRoot(root, sizeof(root)) || max <= 0) return 0;
    char pattern[MAX_PATH] = {};
    sprintf_s(pattern, sizeof(pattern), "%s\\*", root);
    WIN32_FIND_DATAA fd{};
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (fd.cFileName[0] == '.') continue;
        strncpy_s(names[n], kSavePointNameLen, fd.cFileName, _TRUNCATE);
        if (++n >= max) break;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return n;
}

// Which co-op slot a save point came from. Written beside its files as
// ddcoop_slot.txt (not a .json, so restoring never copies it into a campaign),
// and read when a save point is loaded from the main menu, where there is no
// loaded campaign to take the slot from.
int SavePointSlot(const char* name) {
    char clean[kSavePointNameLen] = {}, root[MAX_PATH] = {}, path[MAX_PATH] = {};
    if (!CleanName(name ? name : "", clean, sizeof(clean)) ||
        !SavePointsRoot(root, sizeof(root))) {
        return -1;
    }
    sprintf_s(path, sizeof(path), "%s\\%s\\ddcoop_slot.txt", root, clean);
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return -1;
    char buf[16] = {};
    DWORD got = 0;
    ReadFile(f, buf, sizeof(buf) - 1, &got, nullptr);
    CloseHandle(f);
    const int v = atoi(buf);
    return (v >= 0 && v < kCoopSlots) ? v : -1;
}

// Does a save point of this name already exist? The panel asks before it
// overwrites one -- a save point is the only copy of a moment that cannot be
// played again, and losing one to a mistyped name costs the run that made it.
bool SavePointInfo(const char* name, char* when, size_t when_cap,
                   char* where, size_t where_cap) {
    if (when && when_cap) when[0] = 0;
    if (where && where_cap) where[0] = 0;
    char clean[kSavePointNameLen] = {}, root[MAX_PATH] = {}, path[MAX_PATH] = {};
    if (!CleanName(name ? name : "", clean, sizeof(clean)) ||
        !SavePointsRoot(root, sizeof(root))) {
        return false;
    }
    char dir[MAX_PATH] = {};
    sprintf_s(dir, sizeof(dir), "%s\\%s", root, clean);
    std::vector<char> game;
    const bool have_game = ReadGameFile(dir, &game);
    if (have_game && where && where_cap) SavedLocation(game, where, where_cap);

    sprintf_s(path, sizeof(path), "%s\\%s\\ddcoop_info.txt", root, clean);
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        // No info file (or one from the build that wrote it beside the folder):
        // the game's own save time, minus the seconds.
        char stamp[32] = {};
        if (!have_game || !DsonString(game, "date_time", stamp, sizeof(stamp))) {
            return have_game && where && where[0];
        }
        if (strlen(stamp) >= 16) stamp[16] = 0;
        if (when && when_cap) strncpy_s(when, when_cap, stamp, _TRUNCATE);
        return true;
    }
    char buf[160] = {};
    DWORD got = 0;
    ReadFile(f, buf, sizeof(buf) - 1, &got, nullptr);
    CloseHandle(f);
    buf[got < sizeof(buf) ? got : sizeof(buf) - 1] = 0;
    char* bar = strchr(buf, '|');
    if (bar) {
        *bar = 0;
        if (where && where_cap && !where[0]) strncpy_s(where, where_cap, bar + 1, _TRUNCATE);
    }
    if (when && when_cap) strncpy_s(when, when_cap, buf, _TRUNCATE);
    return true;
}

bool SavePointExists(const char* name) {
    char clean[kSavePointNameLen] = {}, root[MAX_PATH] = {}, path[MAX_PATH] = {};
    if (!CleanName(name ? name : "", clean, sizeof(clean)) ||
        !SavePointsRoot(root, sizeof(root))) {
        return false;
    }
    sprintf_s(path, sizeof(path), "%s\\%s", root, clean);
    const DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

// Delete a save point: its files, then its folder. Only ever one level inside
// DDCoop\savepoints, and only files -- this removes nothing it did not write.
bool DeleteSavePoint(const char* name, char* why, size_t cap) {
    char clean[kSavePointNameLen] = {}, root[MAX_PATH] = {}, dir[MAX_PATH] = {};
    if (!CleanName(name ? name : "", clean, sizeof(clean)) ||
        !SavePointsRoot(root, sizeof(root))) {
        sprintf_s(why, cap, "No such save point.");
        return false;
    }
    sprintf_s(dir, sizeof(dir), "%s\\%s", root, clean);
    const DWORD a = GetFileAttributesA(dir);
    if (a == INVALID_FILE_ATTRIBUTES || !(a & FILE_ATTRIBUTE_DIRECTORY)) {
        sprintf_s(why, cap, "There is no save point called \"%s\".", clean);
        return false;
    }
    char pattern[MAX_PATH] = {};
    sprintf_s(pattern, sizeof(pattern), "%s\\*", dir);
    WIN32_FIND_DATAA fd{};
    HANDLE h = FindFirstFileA(pattern, &fd);
    int removed = 0;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            char f[MAX_PATH] = {};
            sprintf_s(f, sizeof(f), "%s\\%s", dir, fd.cFileName);
            if (DeleteFileA(f)) ++removed;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    if (!RemoveDirectoryA(dir)) {
        sprintf_s(why, cap, "Deleted %d file(s), but the folder would not go.", removed);
        Logf("save point: \"%s\" -- %d file(s) deleted, folder would not go", clean, removed);
        return false;
    }
    Logf("save point: \"%s\" deleted (%d file(s))", clean, removed);
    sprintf_s(why, cap, "Deleted \"%s\" (%d files).", clean, removed);
    return true;
}

bool SaveSavePoint(const char* name, int slot, char* why, size_t cap) {
    char clean[kSavePointNameLen] = {};
    char root[MAX_PATH] = {}, src[MAX_PATH] = {}, dst[MAX_PATH] = {};
    if (!CleanName(name ? name : "", clean, sizeof(clean))) {
        sprintf_s(why, cap, "Give the save point a name first.");
        return false;
    }
    if (!CoopSlotDir(slot, src, sizeof(src)) || !CoopSlotHasCampaign(slot)) {
        sprintf_s(why, cap, "No campaign is loaded to save.");
        return false;
    }
    if (!SavePointsRoot(root, sizeof(root))) return false;
    sprintf_s(dst, sizeof(dst), "%s\\%s", root, clean);
    const int copied = CopyJson(src, dst, true);
    if (copied <= 0) {
        sprintf_s(why, cap, "Could not copy the campaign.");
        return false;
    }
    {
        char marker[MAX_PATH] = {}, num[16] = {};
        sprintf_s(marker, sizeof(marker), "%s\\ddcoop_slot.txt", dst);
        sprintf_s(num, sizeof(num), "%d", slot);
        HANDLE f = CreateFileA(marker, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD put = 0;
            WriteFile(f, num, static_cast<DWORD>(strlen(num)), &put, nullptr);
            CloseHandle(f);
        }
    }
    // WHEN and WHERE, written beside the files.
    //
    // A list of names is only useful to whoever typed them ten minutes ago. The
    // question a player actually asks is "which one was the fight in the
    // Warrens, and was it before or after the campfire" -- so record the date,
    // the time and the room the party was standing in.
    {
        char info[MAX_PATH] = {};
        sprintf_s(info, sizeof(info), "%s\\ddcoop_info.txt", dst);
        SYSTEMTIME st{};
        GetLocalTime(&st);
        char area[40] = {};
        std::vector<char> game;
        if (ReadGameFile(dst, &game)) SavedLocation(game, area, sizeof(area));
        char line[160];
        const int n = sprintf_s(line, sizeof(line), "%04d-%02d-%02d %02d:%02d|%s",
                                st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                                area[0] ? area : "");
        HANDLE f = CreateFileA(info, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD put = 0;
            WriteFile(f, line, static_cast<DWORD>(n), &put, nullptr);
            CloseHandle(f);
        }
    }

    Logf("save point: \"%s\" saved from co-op slot %d (%d file(s))", clean, slot, copied);
    sprintf_s(why, cap, "Saved \"%s\" (%d files).", clean, copied);
    return true;
}

bool LoadSavePoint(const char* name, int slot, char* why, size_t cap) {
    char clean[kSavePointNameLen] = {};
    char root[MAX_PATH] = {}, src[MAX_PATH] = {}, dst[MAX_PATH] = {};
    if (!CleanName(name ? name : "", clean, sizeof(clean)) ||
        !SavePointsRoot(root, sizeof(root))) {
        sprintf_s(why, cap, "No such save point.");
        return false;
    }
    sprintf_s(src, sizeof(src), "%s\\%s", root, clean);
    // No campaign loaded (the main menu): put it back where it came from, and
    // failing that into the first co-op slot that holds a campaign.
    if (slot < 0) slot = SavePointSlot(clean);
    if (slot < 0) {
        for (int s = 0; s < kCoopSlots; ++s) {
            if (CoopSlotHasCampaign(s)) { slot = s; break; }
        }
    }
    if (slot < 0) slot = 0;
    if (!CoopSlotDir(slot, dst, sizeof(dst))) {
        sprintf_s(why, cap, "No co-op slot to restore into.");
        return false;
    }

    // A NET UNDER THE ONE DESTRUCTIVE BUTTON. Restoring replaces the campaign in
    // this slot, and everything played since is gone -- so the campaign about to
    // be replaced is kept as "before restore" first. Loading the wrong save point
    // then costs one more restore rather than the session.
    if (CoopSlotHasCampaign(slot)) {
        // CAPPED AT THREE. The safety copy used to be written to one folder,
        // so a second Load destroyed the campaign the first one had saved --
        // the net only ever caught the most recent fall. These now rotate:
        // "before restore" is the newest, 2 and 3 are older, and the fourth is
        // dropped. Three is enough to walk back a bad restore without the
        // folder growing for the rest of the project.
        {
            char ignored[200] = {}, from[MAX_PATH] = {}, to[MAX_PATH] = {};
            DeleteSavePoint("before restore 3", ignored, sizeof(ignored));
            sprintf_s(from, sizeof(from), "%s\\before restore 2", root);
            sprintf_s(to, sizeof(to), "%s\\before restore 3", root);
            MoveFileA(from, to);
            sprintf_s(from, sizeof(from), "%s\\before restore", root);
            sprintf_s(to, sizeof(to), "%s\\before restore 2", root);
            MoveFileA(from, to);
        }
        char keep[MAX_PATH] = {};
        sprintf_s(keep, sizeof(keep), "%s\\before restore", root);
        const int kept = CopyJson(dst, keep, true);
        if (kept > 0) {
            char marker[MAX_PATH] = {}, num[16] = {};
            sprintf_s(marker, sizeof(marker), "%s\\ddcoop_slot.txt", keep);
            sprintf_s(num, sizeof(num), "%d", slot);
            HANDLE f = CreateFileA(marker, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                   FILE_ATTRIBUTE_NORMAL, nullptr);
            if (f != INVALID_HANDLE_VALUE) {
                DWORD put = 0;
                WriteFile(f, num, static_cast<DWORD>(strlen(num)), &put, nullptr);
                CloseHandle(f);
            }
            Logf("save point: kept the campaign in slot %d as \"before restore\" "
                 "(%d file(s)) before replacing it", slot, kept);
        }
    }

    const int copied = CopyJson(src, dst, true);
    if (copied <= 0) {
        sprintf_s(why, cap, "\"%s\" holds no campaign files.", clean);
        return false;
    }
    Logf("save point: \"%s\" restored into co-op slot %d (%d file(s)) -- the game must "
         "restart to see it", clean, slot, copied);
    sprintf_s(why, cap, "Restored \"%s\" (%d files). Restart to play it.", clean, copied);
    return true;
}

bool RestartGame(const char* why, int tag) {
    char prev[16] = {};
    char mine[16] = {};
    sprintf_s(mine, sizeof(mine), "%d", tag);
    if (GetEnvironmentVariableA("DD_COOP_RESTARTED_FOR", prev, sizeof(prev)) &&
        strcmp(prev, mine) == 0) {
        Logf("restart: NOT restarting again for %d (%s) -- this process was already "
             "restarted for it", tag, why);
        return false;
    }
    SetEnvironmentVariableA("DD_COOP_RESTARTED_FOR", mine);

    char exe[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exe, sizeof(exe));
    std::string cmd = GetCommandLineA();
    // WITHOUT THE INTRO. The restarted game opens on the front end's intro, and a
    // joining guest's input is held at the menu (input_gate: the join drives it), so
    // nobody could click the intro away (2026-10-25, release hand test). The game's
    // own option skips it -- the test harness has always launched with it.
    if (cmd.find("-skipfeflowintro") == std::string::npos) cmd += " -skipfeflowintro";
    std::vector<char> cmdbuf(cmd.begin(), cmd.end());
    cmdbuf.push_back('\0');
    char cwd[MAX_PATH] = {};
    GetCurrentDirectoryA(sizeof(cwd), cwd);
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessA(exe, cmdbuf.data(), nullptr, nullptr, FALSE, 0, nullptr, cwd, &si, &pi)) {
        Logf("restart: could not start the game again (error %lu) -- restart it by hand",
             GetLastError());
        return false;
    }
    Logf("restart: %s -- restarting once so the menu can see it (new pid %lu)", why,
         pi.dwProcessId);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    CrashInfoCleanExit();
    LogClose();
    TerminateProcess(GetCurrentProcess(), 0);
    return true;
}

void SetGuestSlotStatus(const char* text) {
    strncpy_s(g_guest_status, text ? text : "", _TRUNCATE);
}

const char* GuestSlotStatus() { return g_guest_status; }

} // namespace ddc
