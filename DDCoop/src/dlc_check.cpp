// dlc_check.cpp -- can this game load the host's campaign?

#include "dlc_check.h"

#include <windows.h>
#include <cstdio>
#include <cstring>
#include <vector>

#include "log.h"
#include "utf8_files.h"   // last: every path here is UTF-8

namespace ddc {
namespace {

struct Dlc {
    uint32_t app;
    const char* token;     // how the save names it
    const char* title;     // how a player names it
};

// The install's dlc folder is one directory per DLC, "<appid>_<token>", and the
// save names the same tokens. `districts` and `flagellant` are Crimson Court
// content, which is why they map to its app id (a DLC's `features` folder names them).
// NOT HERE: "arena_mp", The Butcher's Circus. Every campaign lists it when the host has it, but
// it is the free player-against-player mode: without it a guest plays the same fights and Hamlet.
constexpr Dlc kDlc[] = {
    {445700u,  "musketeer",        "The Musketeer"},
    {580100u,  "crimson_court",    "The Crimson Court"},
    {580100u,  "districts",        "The Crimson Court"},
    {580100u,  "flagellant",       "The Crimson Court"},
    {702540u,  "shieldbreaker",    "The Shieldbreaker"},
    {735730u,  "color_of_madness", "Color of Madness"},
    {4964110u, "fires_edge",       "The Fire's Edge"},
    {4964110u, "duelist",          "The Fire's Edge"},
    {4964110u, "runaway",          "The Fire's Edge"},
};

char g_title[80] = "";
char g_problem[400] = "";
uint8_t g_problem_player = 0;

const char* TitleOf(uint32_t app) {
    for (const Dlc& d : kDlc) {
        if (d.app == app) return d.title;
    }
    return "a DLC";
}

bool Has(const uint32_t* ids, int n, uint32_t app) {
    for (int i = 0; i < n; ++i) {
        if (ids[i] == app) return true;
    }
    return false;
}

bool ReadWhole(const char* path, std::vector<char>* out) {
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(f, &size) || size.QuadPart > (8ll << 20)) {
        CloseHandle(f);
        return false;
    }
    out->resize(static_cast<size_t>(size.QuadPart));
    DWORD got = 0;
    const BOOL ok = out->empty() ||
                    ReadFile(f, out->data(), static_cast<DWORD>(out->size()), &got, nullptr);
    CloseHandle(f);
    return ok && got == out->size();
}

} // namespace

// THE CAMPAIGN'S OWN LIST. persist.game.json holds two of them: `presented_dlc`
// (what the player was offered when the campaign was made) and `dlc_init` (what
// this campaign actually initialised). Only the second says what the save needs
// -- a campaign created with Crimson Court switched off still lists it as
// presented -- so the search starts there.
int CampaignDlc(const char* profile_dir, uint32_t* ids, int max) {
    char path[MAX_PATH] = {};
    sprintf_s(path, sizeof(path), "%s\\persist.game.json", profile_dir);
    std::vector<char> b;
    if (!ReadWhole(path, &b) || b.empty()) return 0;

    static const char kKey[] = "dlc_init";
    size_t start = 0;
    bool found = false;
    for (size_t i = 0; i + sizeof(kKey) < b.size(); ++i) {
        if (memcmp(b.data() + i, kKey, sizeof(kKey)) == 0) {   // includes the NUL
            start = i + sizeof(kKey);
            found = true;
            break;
        }
    }
    if (!found) return 0;
    // The list that follows is short; a window keeps the search inside it rather
    // than sweeping the rest of the save.
    const size_t end = (start + 4096 < b.size()) ? start + 4096 : b.size();

    int n = 0;
    for (const Dlc& d : kDlc) {
        const size_t len = strlen(d.token);
        for (size_t i = start; i + len + 1 <= end; ++i) {
            if (memcmp(b.data() + i, d.token, len) != 0 || b[i + len] != '\0') continue;
            if (!Has(ids, n, d.app) && n < max) ids[n++] = d.app;
            break;
        }
    }
    return n;
}

int InstalledDlc(uint32_t* ids, int max) {
    char dir[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, dir, sizeof(dir));
    // <game>\_windows\win64\Darkest.exe -> <game>
    for (int up = 0; up < 3; ++up) {
        char* slash = strrchr(dir, '\\');
        if (!slash) return 0;
        *slash = '\0';
    }
    char pattern[MAX_PATH] = {};
    sprintf_s(pattern, sizeof(pattern), "%s\\dlc\\*", dir);
    WIN32_FIND_DATAA fd{};
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
        const uint32_t app = static_cast<uint32_t>(strtoul(fd.cFileName, nullptr, 10));
        if (app && !Has(ids, n, app) && n < max) ids[n++] = app;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return n;
}

bool MissingDlcForCampaign(const char* profile_dir, char* text, size_t cap) {
    if (text && cap) text[0] = '\0';
    uint32_t needs[16] = {};
    uint32_t have[16] = {};
    const int n_need = CampaignDlc(profile_dir, needs, 16);
    const int n_have = InstalledDlc(have, 16);
    if (n_need == 0) return false;          // nothing to check against

    // An install with no dlc folder at all says nothing useful; do not refuse a
    // campaign on the strength of a missing directory.
    if (n_have == 0) {
        Logf("dlc: this install lists no DLC folders -- not checking the campaign");
        return false;
    }

    uint32_t missing[8] = {};
    int n_missing = 0;
    for (int i = 0; i < n_need && n_missing < 8; ++i) {
        if (!Has(have, n_have, needs[i])) missing[n_missing++] = needs[i];
    }
    if (n_missing == 0) return false;
#ifdef DDCOOP_DEV
    // DEVELOPER TEST ONLY: join without them, to see what the game does.
    if (GetEnvironmentVariableA("DD_TEST_IGNORE_DLC", nullptr, 0)) {
        Logf("dlc: DEVELOPER TEST -- %d DLC missing here, joining anyway", n_missing);
        return false;
    }
#endif

    char list[160] = {};
    int w = 0;
    for (int i = 0; i < n_missing; ++i) {
        w += sprintf_s(list + w, sizeof(list) - static_cast<size_t>(w), "%s%s",
                       w ? ", " : "", TitleOf(missing[i]));
    }
    if (text && cap) {
        sprintf_s(text, cap,
                  "The host's campaign uses %s, which this game does not have. Both "
                  "players need it before this campaign can be played together.", list);
    }
    Logf("dlc: campaign needs %d DLC, this install has %d; MISSING: %s", n_need, n_have, list);
    return true;
}

void SetJoinProblem(const char* title, const char* text, uint8_t player) {
    strncpy_s(g_title, title ? title : "", _TRUNCATE);
    strncpy_s(g_problem, text ? text : "", _TRUNCATE);
    g_problem_player = player;
}

const char* JoinProblemTitle() { return g_title; }
const char* JoinProblem() { return g_problem; }
uint8_t JoinProblemPlayer() { return g_problem_player; }

} // namespace ddc
