// mod_check.cpp -- compare the mods a campaign needs against what is installed.

#include "mod_check.h"

#include <windows.h>
#include <cstdio>
#include <cstring>

#include "coop_slots.h"
#include "dd_offsets.h"
#include "dlc_check.h"
#include "ini_gate.h"
#include "join.h"
#include "game_state.h"
#include "log.h"
#include "frame_hook.h"
#include "mem.h"
#include "net.h"

namespace ddc {
namespace {

ModList g_peer{};
bool g_peer_known = false;
unsigned g_sent_at = 0;        // NetConnectCount() when the list last went out, 0 = not yet
bool g_reported = false;

// Where Workshop content lives: steamapps\workshop\content\262060, alongside
// steamapps\common. DERIVED from the running executable rather than hardcoded --
// a literal "C:\Games\steamapps\..." is one Steam library, and on any other
// machine it would report every mod missing, which is a false alarm far worse
// than no alarm.
//
// It sits outside both install directories, so host and guest read the SAME copy
// of every mod. That is why a mismatch here is a genuine missing subscription
// rather than two installs drifting apart.
char g_workshop[MAX_PATH] = {};

bool DirExists(const char* path);

const char* WorkshopRoot() {
    if (g_workshop[0]) return g_workshop;
    char exe[MAX_PATH] = {};
    if (!GetModuleFileNameA(nullptr, exe, sizeof(exe))) return g_workshop;
    // ...\steamapps\common\<game>\_windows\win64\Darkest.exe
    //  1 -> ...\_windows\win64   2 -> ...\_windows   3 -> ...\<game>
    //  4 -> ...\common           5 -> ...\steamapps
    //
    // FIVE, not four. Stopping at `common` produced
    // steamapps\common\workshop\content\262060, which does not exist, so every
    // mod on the guest reported MISSING -- a false alarm that looks exactly like
    // the real failure it is meant to detect.
    for (int i = 0; i < 5; ++i) {
        char* cut = strrchr(exe, '\\');
        if (!cut) return g_workshop;
        *cut = 0;
    }
    sprintf_s(g_workshop, sizeof(g_workshop), "%s\\workshop\\content\\262060", exe);
    // Said out loud once, because a wrong root is indistinguishable from absent
    // mods unless the path itself is visible.
    Logf("mods: looking for Workshop content in %s%s", g_workshop,
         DirExists(g_workshop) ? "" : "  (THAT DIRECTORY DOES NOT EXIST)");
    return g_workshop;
}

// Test hook: pretend the Workshop lives somewhere else, so the mismatch path can
// be exercised without unsubscribing or renaming anybody's real mods.
void SetWorkshopRoot(const char* path) {
    if (path && path[0]) strncpy_s(g_workshop, sizeof(g_workshop), path, _TRUNCATE);
}

bool DirExists(const char* path) {
    const DWORD a = GetFileAttributesA(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

// Read a whole file, capped. Save files are small; a cap keeps a corrupt length
// from turning into a huge allocation.
bool ReadAll(const char* path, char* buf, size_t cap, size_t* got) {
    *got = 0;
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD n = 0;
    const BOOL ok = ReadFile(h, buf, static_cast<DWORD>(cap), &n, nullptr);
    CloseHandle(h);
    if (!ok) return false;
    *got = n;
    return true;
}

// Find a NUL-terminated marker inside binary data. The save is DSON, not text,
// so plain strstr would stop at the first embedded zero.
const char* FindTag(const char* data, size_t len, const char* tag) {
    const size_t t = strlen(tag);
    if (len < t) return nullptr;
    for (size_t i = 0; i + t <= len; ++i) {
        if (memcmp(data + i, tag, t) == 0) return data + i;
    }
    return nullptr;
}

} // namespace

bool ReadRequiredMods(const char* save_dir, ModList* out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!save_dir || !save_dir[0]) return false;

    char path[MAX_PATH] = {};
    sprintf_s(path, sizeof(path), "%s\\persist.game.json", save_dir);

    static char buf[262144];
    size_t len = 0;
    if (!ReadAll(path, buf, sizeof(buf), &len) || len == 0) return false;

    // The mod list lives between these two markers. Bounding the scan matters:
    // "name" appears all over a save, and only the occurrences inside this span
    // are mod ids -- the ones after presented_dlc are DLC names like "arena_mp",
    // which are not Workshop content and must not be reported as missing mods.
    const char* start = FindTag(buf, len, "applied_ugcs_1_0");
    const char* end = FindTag(buf, len, "presented_dlc");
    // After it comes a second list, of mods the campaign once had and cannot lose. The game mounts the first.
    const char* kept = FindTag(buf, len, "persistent_ugcs");
    if (kept && kept > start && (!end || kept < end)) end = kept;
    if (!start) return true;                      // no mod section at all: none required
    if (!end || end < start) end = buf + len;

    const char* p = start;
    while (p < end && out->count < kMaxMods) {
        const size_t remain = static_cast<size_t>(end - p);
        const char* n = FindTag(p, remain, "name");
        if (!n) break;
        // After "name\0" comes padding, then a u32 length, then the id. The
        // padding is not fixed, so the length is located by scanning forward for
        // a plausible value rather than assuming an offset.
        const char* q = n + 5;
        bool taken = false;
        for (int skip = 0; skip < 8 && q + 4 < end; ++skip, ++q) {
            uint32_t slen = 0;
            memcpy(&slen, q, sizeof(slen));
            if (slen < 2 || slen > kModIdLen) continue;
            const char* s = q + 4;
            if (s + slen > end) continue;
            if (s[slen - 1] != 0) continue;       // ids are NUL-terminated
            bool printable = true;
            for (uint32_t i = 0; i + 1 < slen; ++i) {
                if (s[i] < 0x20 || s[i] > 0x7E) { printable = false; break; }
            }
            if (!printable) continue;
            // DE-DUPLICATE. A DSON file carries its field names in a meta block
            // and the values in a data block, so every id is encountered twice
            // and the first run of this reported "6 mods" for a campaign with
            // three. A mod required twice is still one mod, and a doubled list
            // would also double the missing-mod report the player reads.
            bool seen = false;
            for (int k = 0; k < out->count; ++k) {
                if (strcmp(out->id[k], s) == 0) { seen = true; break; }
            }
            if (!seen) {
                strncpy_s(out->id[out->count], kModIdLen, s, _TRUNCATE);
                ++out->count;
            }
            p = s + slen;
            taken = true;
            break;
        }
        if (!taken) p = n + 5;
    }
    return true;
}

// The mod's title, out of its own project.xml.
//
// A Workshop id is a number the player has never seen. "946034275 is missing"
// is technically complete and practically useless; "Faster Walking (946034275)"
// can be acted on. The id is kept alongside because it is what the Workshop URL
// needs.
bool ReadModTitle(const char* id, char* out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = 0;
    if (!id || !id[0]) return false;

    char path[MAX_PATH] = {};
    sprintf_s(path, sizeof(path), "%s\\%s\\project.xml", WorkshopRoot(), id);
    static char xml[65536];
    size_t len = 0;
    if (!ReadAll(path, xml, sizeof(xml) - 1, &len) || len == 0) return false;
    xml[len] = 0;

    const char* open = strstr(xml, "<Title>");
    if (!open) return false;
    open += 7;
    const char* close = strchr(open, '<');
    if (!close || close <= open) return false;

    // XML entities, decoded by hand -- titles really do contain "&amp;", and a
    // warning that prints raw entities looks like a bug in the warning.
    size_t w = 0;
    for (const char* p = open; p < close && w + 1 < cap; ) {
        struct { const char* ent; char ch; } kEnts[] = {
            {"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'},
            {"&quot;", '"'}, {"&apos;", '\''},
        };
        bool matched = false;
        for (const auto& e : kEnts) {
            const size_t n = strlen(e.ent);
            if (static_cast<size_t>(close - p) >= n && strncmp(p, e.ent, n) == 0) {
                out[w++] = e.ch;
                p += n;
                matched = true;
                break;
            }
        }
        if (matched) continue;
        const unsigned char c = static_cast<unsigned char>(*p++);
        out[w++] = (c >= 0x20 && c <= 0x7E) ? static_cast<char>(c) : '?';
    }
    out[w] = 0;
    return w > 0;
}

bool ModIsInstalled(const char* id) {
    if (!id || !id[0]) return false;
    char path[MAX_PATH] = {};
    sprintf_s(path, sizeof(path), "%s\\%s", WorkshopRoot(), id);
    if (DirExists(path)) return true;
    // Not a Workshop id: look for a local mod folder of that name next to the
    // executable, which is where non-Steam mods are unpacked.
    char exe[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exe, sizeof(exe));
    char* cut = strrchr(exe, '\\');
    if (!cut) return false;
    *cut = 0;
    // exe sits in _windows\win64; the mods folder is two levels up.
    char local[MAX_PATH] = {};
    sprintf_s(local, sizeof(local), "%s\\..\\..\\mods\\%s", exe, id);
    return DirExists(local);
}

bool CurrentSaveDir(char* out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = 0;
    const uintptr_t darkest = DarkestInstance();
    if (!darkest) return false;

    // The campaign's directory name is the string the loader itself uses, at
    // Darkest+1 -- "profile_0" in local mode, "steam_profile_0" otherwise.
    char name[132] = {};
    const uintptr_t field = darkest + 1;
    if (IsBadReadPtr(reinterpret_cast<void*>(field), sizeof(name) - 1)) return false;
    __try {
        memcpy(name, reinterpret_cast<const void*>(field), sizeof(name) - 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    name[sizeof(name) - 1] = 0;
    for (size_t i = 0; i < sizeof(name) - 1; ++i) {
        if (!name[i]) break;
        if (name[i] < 0x20 || name[i] > 0x7E) { name[i] = 0; break; }
    }
    if (!name[0]) return false;

    // Campaigns live in the co-op folder while the mod is installed.
    char root[MAX_PATH] = {};
    if (!CoopRoot(root, sizeof(root))) return false;
    sprintf_s(out, cap, "%s\\%s", root, name);
    return true;
}

void SendModListIfHost() {
    if (CurrentRole() != Role::Host || !NetPeerConnected()) return;
    // Only once a campaign is actually loaded -- before that there is no save
    // directory to read and the answer would be an empty list, which the guest
    // would take as "this campaign needs no mods".
    const int state = CurrentGameState();
    if (state < 5 || state > 20) {
        if (state >= 21 && state <= 24) g_sent_at = 0;   // the menu: the next campaign has its own list
        return;
    }
    // Again for every player who connects: one who joined later was never told, and a mod missing
    // on that PC went unsaid.
    if (g_sent_at == NetConnectCount()) return;

    char dir[MAX_PATH] = {};
    if (!CurrentSaveDir(dir, sizeof(dir))) return;

    ModList m{};
    if (!ReadRequiredMods(dir, &m)) return;
    // Name them here, on the machine that HAS them. The guest cannot.
    for (int i = 0; i < m.count; ++i) {
        ReadModTitle(m.id[i], m.name[i], kModNameLen);
    }
    const bool again = g_sent_at != 0;
    g_sent_at = NetConnectCount();
    if (again) {
        Logf("mods: another player has connected -- telling them the %d mod(s) too", m.count);
        SendModList(m);
        return;
    }
    Logf("mods: this campaign requires %d mod(s); telling the guest", m.count);
    for (int i = 0; i < m.count; ++i) {
        Logf("   requires %s%s%s", m.id[i], m.name[i][0] ? "  " : "", m.name[i]);
    }
    SendModList(m);
}

namespace {
bool g_mods_missing = false;

// DEVELOPER TEST ONLY ([diag] test_lose_mods=N): the first N campaigns loaded here load without
// mods, as the game itself does when it cannot read the save's list.
void TestLoseMods() {
#ifdef DDCOOP_DEV
    static int left = -1;
    if (left < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        if (char* slash = strrchr(ini, '\\')) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        left = static_cast<int>(DdcIniInt("diag", "test_lose_mods", 0, ini));
    }
    const uintptr_t darkest = DarkestInstance();
    uintptr_t mods[2] = {};
    if (left <= 0 || !darkest || !SafeCopy(darkest + off::kDarkest_CampaignMods, mods, sizeof(mods)) ||
        mods[1] == mods[0]) {
        return;
    }
    --left;
    *reinterpret_cast<volatile uintptr_t*>(darkest + off::kDarkest_CampaignMods + 8) = mods[0];
    Logf("mods: DEVELOPER TEST -- this campaign loads without its mods");
#endif
}

// The game loaded a campaign without mods that are installed here. A guest loads it once more
// (each load reads the list again); if that does not help, it leaves and says why. A host is told.
void ModsNotLoaded(int missing, const char* first) {
    static int tries = 0;
    if (!missing) {
        tries = 0;
        if (g_mods_missing) SetJoinProblem("", "");
        g_mods_missing = false;
        return;
    }
    g_mods_missing = true;
    const Role role = CurrentRole();
    if (role == Role::Guest && ++tries == 1) {
        RequestRejoin("the game loaded the campaign without all of its mods");
        return;
    }
    char text[400] = {};
    sprintf_s(text, sizeof(text), "The game loaded this campaign without %d of its mods (%s%s), although they are "
              "installed. This happens in the game itself now and then. Close the game, start it again and %s. "
              "Playing on would show another fight than the other players see.", missing, first,
              missing > 1 ? ", ..." : "", role == Role::Guest ? "join again" : "load the campaign again");
    SetJoinProblem("THE GAME DID NOT LOAD ALL MODS", text);
    if (role != Role::Guest) return;
    DlcMissingMsg m{};
    sprintf_s(m.text, sizeof(m.text), "That player's game loaded the campaign without %d of its mods (%s%s). They "
              "have to start their game again and join again.", missing, first, missing > 1 ? ", ..." : "");
    SendDlcMissing(m);
    tries = 0;
    JoinCannotLoad();
    LeaveToMainMenu();
}
} // namespace

bool CampaignModsMissing() { return g_mods_missing; }

void CheckLoadedMods() {
    static ModList want{};                        // what the save asks for, read while it is loaded
    static bool have_want = false, checked = false;
    static int last = -1;
    const int state = CurrentGameState();
    const bool loading = state == 1 || state == 2;    // the only two in which the game takes a save's mods
    if (loading && last != 1 && last != 2) checked = have_want = false;
    last = state;
    if (state < 5 || state > 20) {
        if (state == 1) TestLoseMods();
        if (loading && !have_want) {
            char dir[MAX_PATH] = {};
            have_want = CurrentSaveDir(dir, sizeof(dir)) && ReadRequiredMods(dir, &want);
        }
        return;
    }
    if (checked) return;
    const uintptr_t darkest = DarkestInstance();
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    uintptr_t services = 0, mods[2] = {}, have[2] = {};
    if (!darkest || !SafeCopy(base + off::kGlobal_UserServices, &services, sizeof(services)) || !services ||
        !SafeCopy(darkest + off::kDarkest_CampaignMods, mods, sizeof(mods)) || mods[1] < mods[0] ||
        !SafeCopy(services + off::kServices_InstalledMods, have, sizeof(have)) || have[1] < have[0]) {
        return;
    }
    checked = true;
    // A guest: what the host's campaign needs as well. The save here is this game's own by now, and
    // lacks the mods it was loaded without.
    if (CurrentRole() == Role::Guest && g_peer_known) {
        for (int i = 0; i < g_peer.count && want.count < kMaxMods; ++i) {
            bool seen = false;
            for (int k = 0; k < want.count; ++k) seen = seen || !strcmp(want.id[k], g_peer.id[i]);
            if (!seen) strncpy_s(want.id[want.count++], kModIdLen, g_peer.id[i], _TRUNCATE);
        }
    }

    struct Mod { char id[0x80]; char source[0x40]; };
    static_assert(sizeof(Mod) == off::kCampaignMod_Size, "a campaign's mod is id and source");
    const size_t count = (mods[1] - mods[0]) / sizeof(Mod);
    size_t found = 0, files = 0;
    bool loaded[kMaxMods] = {};
    for (size_t i = 0; i < count && i < 512; ++i) {
        Mod m{};
        if (!SafeCopy(mods[0] + i * sizeof(Mod), &m, sizeof(m))) break;
        m.id[sizeof(m.id) - 1] = m.source[sizeof(m.source) - 1] = 0;
        uintptr_t item = 0;
        for (uintptr_t at = have[0]; at < have[1]; at += sizeof(uintptr_t)) {
            uintptr_t p = 0;
            Mod is{};
            if (!SafeCopy(at, &p, sizeof(p)) || !p ||
                !SafeCopy(p + off::kInstalledMod_Id, is.id, sizeof(is.id)) ||
                !SafeCopy(p + off::kInstalledMod_Source, is.source, sizeof(is.source))) {
                continue;
            }
            is.id[sizeof(is.id) - 1] = is.source[sizeof(is.source) - 1] = 0;
            if (!strcmp(is.id, m.id) && !strcmp(is.source, m.source)) { item = p; break; }
        }
        if (!item) {
            Logf("mods: the game did not find %s (%s) in its own list of installed mods", m.id, m.source);
            continue;
        }
        uintptr_t list[2] = {};
        SafeCopy(item + off::kInstalledMod_Files, list, sizeof(list));
        const size_t n = list[1] > list[0] ? (list[1] - list[0]) / off::kInstalledMod_FileSize : 0;
        // No modfiles.txt at all is the mod's own fault, and the same on every game.
        char dir[MAX_PATH] = {}, listed[MAX_PATH + 16] = {};
        if (!n && SafeCopy(item + off::kInstalledMod_Dir, dir, sizeof(dir) - 1)) {
            sprintf_s(listed, sizeof(listed), "%s/modfiles.txt", dir);
            // Unknown (the folder is not found under that name) counts as a failure.
            const bool there = GetFileAttributesA(dir) == INVALID_FILE_ATTRIBUTES ||
                               GetFileAttributesA(listed) != INVALID_FILE_ATTRIBUTES;
            Logf(there ? "mods: %s (%s) was loaded without a list of its files"
                       : "mods: %s (%s) has no modfiles.txt, so the game takes nothing from it", m.id, m.source);
        }
        ++found;
        files += n;
        for (int k = 0; k < want.count; ++k) loaded[k] = loaded[k] || !strcmp(want.id[k], m.id);
    }
    Logf("mods: this game loaded the campaign with %zu of its %zu mod(s), %zu file(s) in all%s", found, count,
         files, have_want ? "" : " (the save's own list could not be read)");
    if (!have_want) return;
    int missing = 0;
    char first[kModNameLen] = {};
    for (int k = 0; k < want.count; ++k) {
        // Not installed at all is MOD MISMATCH's business: starting again would not help there.
        if (loaded[k] || !ModIsInstalled(want.id[k])) continue;
        char title[kModNameLen] = {};
        ReadModTitle(want.id[k], title, sizeof(title));
        Logf("mods: NOT LOADED here: %s %s -- the save asks for it and it is installed", want.id[k], title);
        if (!missing++) strncpy_s(first, title[0] ? title : want.id[k], _TRUNCATE);
    }
    ModsNotLoaded(missing, first);
}

void OnPeerModList(const ModList& m) {
    g_peer = m;
    g_peer_known = true;

    char missing[kMaxMods][kModIdLen] = {};
    char titles[kMaxMods][kModNameLen] = {};
    const int n = ModMismatch(missing, titles, kMaxMods);
    if (n == 0) {
        Logf("mods: the host's campaign requires %d mod(s) and all are installed "
             "here", m.count);
        return;
    }
    Logf("MOD MISMATCH: the host's campaign requires %d mod(s), %d of which are "
         "NOT installed here. Actor ids and skill ids come from mods, so a fight "
         "run without them is wrong rather than merely different:",
         m.count, n);
    for (int i = 0; i < n; ++i) {
        Logf("   MISSING %s%s%s", titles[i][0] ? titles[i] : "(unnamed)",
             "   steam id ", missing[i]);
    }
}

int ModMismatch(char out[kMaxMods][kModIdLen], char names[kMaxMods][kModNameLen], int max) {
    if (!g_peer_known) return 0;
    int n = 0;
    for (int i = 0; i < g_peer.count && n < max; ++i) {
        if (ModIsInstalled(g_peer.id[i])) continue;
        strncpy_s(out[n], kModIdLen, g_peer.id[i], _TRUNCATE);
        if (names) strncpy_s(names[n], kModNameLen, g_peer.name[i], _TRUNCATE);
        ++n;
    }
    if (n && !g_reported) g_reported = true;
    return n;
}

void OverrideWorkshopRoot(const char* path) { SetWorkshopRoot(path); }

bool PeerModsKnown() { return g_peer_known; }
int PeerModCount() { return g_peer_known ? g_peer.count : 0; }

} // namespace ddc
