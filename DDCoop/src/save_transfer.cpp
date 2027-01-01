#include "save_transfer.h"
#include "resync.h"

#include <windows.h>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "coop_slots.h"
#include "dlc_check.h"
#include "game_state.h"
#include "hamlet_mirror.h"
#include "join.h"
#include "log.h"
#include "net.h"
#include "save_isolation.h"

namespace ddc {
namespace {

bool g_on = false;
uint32_t g_next_sync = 1;

// Guest staging: nothing touches the disk until the set is complete.
uint32_t g_rx_sync = 0;
uint32_t g_rx_expected = 0;
SaveEndMsg g_end_held{};              // received whole, waiting to be put in place
bool g_end_is_held = false;
uint64_t g_rx_campaign = 0;
char g_rx_label[48] = {};
bool g_rx_bad = false;
std::map<std::string, std::vector<char>> g_rx_files;

bool ReadWhole(const char* path, std::vector<char>* out) {
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(f, &size) || size.QuadPart > (64ll << 20)) {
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

// Why the last file could not be written, for the player and the log.
struct WriteFault {
    DWORD error = 0;
    char file[MAX_PATH] = {};
} g_fault;

void NoteFault(const char* path, DWORD error) {
    g_fault.error = error;
    strncpy_s(g_fault.file, path, _TRUNCATE);
}

// ALL OF A CAMPAIGN OR NONE OF IT, in two steps. Stage: every file that differs is
// written in full beside its place (<name>.ddcoop_tmp). Commit: each is swapped in
// with one rename. A campaign that cannot be staged completely changes nothing --
// writing file by file left "16 of 18" on disk on 2026-10-10, and the game then
// loaded that mixture.
// 0 = could not be written, 1 = staged, 2 = already identical.
int StageFile(const char* path, const std::vector<char>& data) {
    std::vector<char> have;
    if (ReadWhole(path, &have) && have == data) return 2;
    char tmp[MAX_PATH] = {};
    sprintf_s(tmp, sizeof(tmp), "%s.ddcoop_tmp", path);
    HANDLE f = CreateFileA(tmp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        NoteFault(tmp, GetLastError());
        return 0;
    }
    DWORD put = 0;
    const BOOL ok = data.empty() ||
                    WriteFile(f, data.data(), static_cast<DWORD>(data.size()), &put, nullptr);
    const DWORD error = ok ? ERROR_DISK_FULL : GetLastError();   // written short: no room
    CloseHandle(f);
    if (!ok || put != data.size()) {
        NoteFault(tmp, error);
        DeleteFileA(tmp);
        return 0;
    }
    return 1;
}

void UnstageFile(const char* path) {
    char tmp[MAX_PATH] = {};
    sprintf_s(tmp, sizeof(tmp), "%s.ddcoop_tmp", path);
    DeleteFileA(tmp);
}

bool CommitFile(const char* path) {
    char tmp[MAX_PATH] = {};
    sprintf_s(tmp, sizeof(tmp), "%s.ddcoop_tmp", path);
    if (MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) return true;
    NoteFault(path, GetLastError());
    DeleteFileA(tmp);
    return false;
}

// Some program (the game, a virus scanner, a backup) has this file open in a way that keeps it
// from being replaced. Asked before a campaign is put in place: it then waits for the file to
// be free, however long that takes, rather than ending half replaced.
bool FileBusy(const char* path) {
    const HANDLE f = CreateFileA(path, DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        CloseHandle(f);
        return false;
    }
    return GetLastError() == ERROR_SHARING_VIOLATION;
}

// WHAT WENT WRONG, IN WORDS A PLAYER CAN ACT ON. From Windows' own answer and the free space as
// it is: "disk full" is only said when the disk is full.
void ExplainFault(const char* dir, uint64_t needed, char* mine, size_t mine_cap, char* theirs,
                  size_t theirs_cap) {
    ULARGE_INTEGER room{};
    const bool measured = GetDiskFreeSpaceExW(u8::Wide(dir).c_str(), &room, nullptr, nullptr) != 0;
    const DWORD e = g_fault.error;
    Logf("save transfer: writing %s failed with Windows error %lu; free space there: %s%llu MB, "
         "needed %llu KB", g_fault.file, e, measured ? "" : "not known, ",
         static_cast<unsigned long long>(room.QuadPart >> 20),
         static_cast<unsigned long long>(needed >> 10));
    if (e == ERROR_DISK_FULL || e == ERROR_HANDLE_DISK_FULL || (measured && room.QuadPart < needed)) {
        sprintf_s(mine, mine_cap, "The disk with your Documents folder is full. Make room, then "
                  "join again (F9).");
        sprintf_s(theirs, theirs_cap, "The campaign cannot be saved on their PC: the disk is full.");
    } else if (e == ERROR_ACCESS_DENIED || e == ERROR_FILE_NOT_FOUND ||
               e == ERROR_PATH_NOT_FOUND || e == ERROR_WRITE_PROTECT || e == ERROR_VIRUS_INFECTED) {
        // Controlled folder access answers "access denied" or "not found" for a new file or folder.
        sprintf_s(mine, mine_cap,
                  "Windows does not let the game write to Documents\\Darkest\\DDCoop (error %lu). "
                  "Open Windows Security > Virus & threat protection > Ransomware protection, and "
                  "allow Darkest.exe under Controlled folder access (or check your antivirus). "
                  "Then join again (F9).", e);
        sprintf_s(theirs, theirs_cap, "Windows on their PC does not let the game write to the "
                  "Documents folder. Their screen says what to change.");
    } else {
        sprintf_s(mine, mine_cap,
                  "Windows could not write to Documents\\Darkest\\DDCoop (error %lu). Check that the "
                  "Documents folder can be opened (OneDrive, a disconnected drive), then join "
                  "again (F9).", e);
        sprintf_s(theirs, theirs_cap, "The campaign could not be saved in the Documents folder of "
                  "their PC (Windows error %lu).", e);
    }
}

// A name from the wire is only ever a plain "<something>.json": no directories,
// no drive, no parent references. The host is trusted to be the host, not to
// choose where this machine writes.
bool SafeName(const char* n) {
    const size_t len = strnlen(n, 64);
    if (len < 6 || len >= 48) return false;
    if (_stricmp(n + len - 5, ".json") != 0) return false;
    for (size_t i = 0; i < len; ++i) {
        const char c = n[i];
        if (c == '\\' || c == '/' || c == ':' || c < 32) return false;
    }
    return strstr(n, "..") == nullptr;
}

// Is this persist.game.json a campaign standing in a dungeon? 1 yes, 0 in the
// Hamlet, -1 unreadable. Binary saves carry the field as the name "inraid", its
// terminator, then the value byte (measured on real saves: "inraid\0\x01raid...");
// plain-JSON ones as text.
int InRaidFlag(const std::vector<char>& d) {
    for (size_t i = 0; i + 8 <= d.size(); ++i) {
        if (memcmp(d.data() + i, "inraid", 6) != 0) continue;
        if (d[i + 6] == '\0') return d[i + 7] ? 1 : 0;
        size_t j = i + 6;
        while (j < d.size() && (d[j] == '"' || d[j] == ' ' || d[j] == ':')) ++j;
        if (j + 4 <= d.size() && memcmp(d.data() + j, "true", 4) == 0) return 1;
        if (j + 5 <= d.size() && memcmp(d.data() + j, "false", 5) == 0) return 0;
    }
    return -1;
}

} // namespace

int SaveFileInRaid(const char* persist_game_path) {
    HANDLE f = CreateFileA(persist_game_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return -1;
    std::vector<char> d;
    LARGE_INTEGER size{};
    if (GetFileSizeEx(f, &size) && size.QuadPart > 0 && size.QuadPart < (16 << 20)) {
        d.resize(static_cast<size_t>(size.QuadPart));
        DWORD got = 0;
        if (!ReadFile(f, d.data(), static_cast<DWORD>(d.size()), &got, nullptr)) got = 0;
        d.resize(got);
    }
    CloseHandle(f);
    return d.empty() ? -1 : InRaidFlag(d);
}

void InstallSaveTransfer(int enabled) {
    g_on = enabled != 0;
    if (g_on) {
        Logf("save transfer ON -- the campaign travels over the connection; the guest "
             "keeps it in its own co-op slot");
    }
}

bool SaveTransferOn() { return g_on; }

int StreamProfile(const char* dir, uint64_t campaign_id, const char* label) {
    if (!g_on || !NetPeerConnected() || !campaign_id) return -1;

    std::vector<std::string> names;
    char pattern[MAX_PATH] = {};
    sprintf_s(pattern, sizeof(pattern), "%s\\*.json", dir);
    WIN32_FIND_DATAA fd{};
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return -1;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && SafeName(fd.cFileName)) {
            names.push_back(fd.cFileName);
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    if (names.empty()) return -1;

    // Read everything first: a file that cannot be read means nothing is sent.
    std::vector<std::vector<char>> blobs(names.size());
    uint64_t total = 0;
    for (size_t i = 0; i < names.size(); ++i) {
        char path[MAX_PATH] = {};
        sprintf_s(path, sizeof(path), "%s\\%s", dir, names[i].c_str());
        if (!ReadWhole(path, &blobs[i])) {
            Logf("save transfer: could not read %s -- not sending a partial campaign",
                 names[i].c_str());
            return -1;
        }
        total += blobs[i].size();
    }

    const uint32_t id = g_next_sync++;
    SaveBeginMsg b{};
    b.sync_id = id;
    b.file_count = static_cast<uint32_t>(names.size());
    b.campaign_id = campaign_id;
    strncpy_s(b.label, sizeof(b.label), label ? label : "", _TRUNCATE);
    SendSaveBegin(b);
    for (size_t i = 0; i < names.size(); ++i) {
        const std::vector<char>& d = blobs[i];
        uint32_t off = 0;
        do {
            const uint32_t left = static_cast<uint32_t>(d.size()) - off;
            const uint32_t len = left > kSaveChunkData ? kSaveChunkData : left;
            SaveChunkHeader c{};
            c.sync_id = id;
            strncpy_s(c.name, sizeof(c.name), names[i].c_str(), _TRUNCATE);
            c.total = static_cast<uint32_t>(d.size());
            c.offset = off;
            c.len = len;
            SendSaveChunk(c, d.empty() ? nullptr : d.data() + off);
            off += len;
        } while (off < d.size());
    }
    SaveEndMsg e{};
    e.sync_id = id;
    e.file_count = b.file_count;
    e.total_bytes = static_cast<uint32_t>(total);
    SendSaveEnd(e);
    Logf("save transfer: sent %u save file(s), %llu bytes, campaign %016llX (\"%s\")",
         b.file_count, static_cast<unsigned long long>(total),
         static_cast<unsigned long long>(campaign_id), b.label);
    return static_cast<int>(b.file_count);
}

void OnSaveBegin(const SaveBeginMsg& m) {
    if (CurrentRole() != Role::Guest) return;
    g_rx_files.clear();
    g_rx_sync = m.sync_id;
    g_rx_expected = m.file_count;
    g_rx_campaign = m.campaign_id;
    memcpy(g_rx_label, m.label, sizeof(g_rx_label));
    g_rx_label[sizeof(g_rx_label) - 1] = 0;
    for (char* c = g_rx_label; *c; ++c) if (*c < 0x20 || *c > 0x7E) *c = '?';
    g_end_is_held = false;            // a newer campaign replaces one that was waiting
    g_rx_bad = m.file_count == 0 || m.file_count > 64 || m.campaign_id == 0;
}

void OnSaveChunk(const SaveChunkHeader& h, const char* data, int len) {
    if (CurrentRole() != Role::Guest || h.sync_id != g_rx_sync || g_rx_bad) return;
    char name[48] = {};
    memcpy(name, h.name, sizeof(name) - 1);
    if (!SafeName(name) || len < 0 || static_cast<uint32_t>(len) != h.len ||
        h.total > (64u << 20) || h.offset > h.total || h.len > h.total - h.offset) {
        Logf("save transfer: rejected a malformed piece of %s", name);
        g_rx_bad = true;
        return;
    }
    // Memory: each new name allocated `total` (up to 64 MB) and the file count was only checked
    // at SaveEnd -- 100 names could take 6 GB (security review 2026-12-09). New names only up to
    // the announced count, and all files together within 64 MB.
    if (g_rx_files.find(name) == g_rx_files.end()) {
        size_t sum = 0;
        for (const auto& f : g_rx_files) sum += f.second.size();
        if (g_rx_files.size() >= g_rx_expected || sum + h.total > (64u << 20)) {
            Logf("save transfer: rejected %s -- more files or bytes than the host announced", name);
            g_rx_bad = true;
            return;
        }
    }
    std::vector<char>& buf = g_rx_files[name];
    if (buf.size() != h.total) buf.assign(h.total, 0);
    if (len) memcpy(buf.data() + h.offset, data, static_cast<size_t>(len));
}

// NOT OVER A SAVE THE ENGINE IS STILL WRITING. The host's "next
// save" lands just after the guest, following it, entered the same area -- whose
// own save is then still queued on the engine's storage thread. Written now, the
// engine's queued write lands after ours and puts this game's old file back over
// the host's; and the unload that follows frees the data that command still
// points at (both guests crashed on the storage thread). Held until the engine's
// save queue is empty -- its own state, not a wait.
//
// NOR WHILE THIS GAME IS LOADING A CAMPAIGN: it saves what it loaded at the end of that, over the
// host's files, and the reload that follows got that save instead (no mods, 2026-12-31). Held until
// the game rests in the dungeon or the Hamlet -- where a reload leaves from -- or is at the menu.
bool LoadingACampaign() {
    const int s = CurrentGameState();
    return s == 1 || s == 2 || s == 25 || (s >= 5 && s <= 20 && s != 8 && s != 19);
}

void OnSaveEnd(const SaveEndMsg& m) {
    if (CurrentRole() != Role::Guest || m.sync_id != g_rx_sync) return;
    if (LoadingACampaign()) {
        if (!g_end_is_held) {
            Logf("save transfer: the host's campaign is here, but this game is still loading the one "
                 "before -- it is put in place the moment that is done");
            SetGuestSlotStatus("The host's campaign is here. It opens as soon as this game has finished "
                               "loading the one before. If it never does, close the game and join again.");
        }
        g_end_held = m;
        g_end_is_held = true;
        return;
    }
    if (EngineSaveInFlight()) {
        if (!g_end_is_held) {
            Logf("save transfer: the host's campaign is here, but this game is still writing "
                 "its own save -- it is put in place the moment that is done");
        }
        g_end_held = m;
        g_end_is_held = true;
        return;
    }
    uint64_t total = 0;
    for (const auto& kv : g_rx_files) total += kv.second.size();
    if (g_rx_bad || g_rx_files.size() != m.file_count || m.file_count != g_rx_expected ||
        total != m.total_bytes) {
        Logf("save transfer: incomplete campaign (%zu of %u file(s), %llu of %u bytes) -- "
             "NOT written", g_rx_files.size(), m.file_count,
             static_cast<unsigned long long>(total), m.total_bytes);
        g_end_is_held = false;
        g_rx_files.clear();
        return;
    }

    // WHERE IT GOES: the slot already holding this campaign, else an empty one.
    // Never a slot with anything else in it.
    bool reused = false;
    const int slot = ChooseGuestSlot(g_rx_campaign, -1, &reused, ResyncGuestProfile());
    char dir[MAX_PATH] = {};
    if (slot < 0 || !CoopSlotDir(slot, dir, sizeof(dir))) {
        Logf("save transfer: NO FREE CO-OP SLOT for the host's campaign \"%s\" -- all %d "
             "co-op slots hold other campaigns, and none is overwritten. Nothing written",
             g_rx_label, kCoopSlots);
        SetGuestSlotStatus("No free co-op save slot for the host's campaign. Delete a "
                           "co-op campaign in the game's menu, then rejoin.");
        g_end_is_held = false;
        g_rx_files.clear();
        return;
    }
    CreateDirectoryA(dir, nullptr);

    // Town or dungeon, before and after -- see the restart below.
    int old_raid = -1, new_raid = -1;
    {
        char game[MAX_PATH] = {};
        sprintf_s(game, sizeof(game), "%s\\persist.game.json", dir);
        std::vector<char> have;
        if (ReadWhole(game, &have)) old_raid = InRaidFlag(have);
        auto it = g_rx_files.find("persist.game.json");
        if (it != g_rx_files.end()) new_raid = InRaidFlag(it->second);
    }
    const int state_now = CurrentGameState();
    const bool at_menu = state_now >= 21 && state_now <= 24;

    // STAGE everything first. If any file cannot be written, nothing is changed:
    // the copy that was here (if any) is still whole.
    std::vector<std::string> staged;
    int written = 0, failed = 0;
    for (const auto& kv : g_rx_files) {
        char path[MAX_PATH] = {};
        sprintf_s(path, sizeof(path), "%s\\%s", dir, kv.first.c_str());
        const int r = StageFile(path, kv.second);
        if (r == 0) { ++failed; break; }
        if (r == 1) staged.push_back(path);
        ++written;
    }
    if (failed) {
        for (const std::string& path : staged) UnstageFile(path.c_str());
        Logf("save transfer: the host's campaign \"%s\" could NOT be written into co-op slot "
             "%d -- nothing was changed, and nothing is loaded", g_rx_label, slot + 1);
        char mine[400] = {};
        DlcMissingMsg m{};
        ExplainFault(dir, total, mine, sizeof(mine), m.text, sizeof(m.text));
        SetGuestSlotStatus(mine);
        SetJoinProblem("THE HOST'S CAMPAIGN COULD NOT BE SAVED ON THIS PC", mine);
        SendDlcMissing(m);
        JoinCannotLoad();
        g_end_is_held = false;
        g_rx_files.clear();
        return;
    }
    // A FILE IN USE BY ANOTHER PROGRAM: wait for it, however long it takes. Nothing has been
    // changed yet; PollSaveTransfer asks again every frame.
    for (const std::string& path : staged) {
        if (!FileBusy(path.c_str())) continue;
        if (!g_end_is_held) {
            Logf("save transfer: %s is in use by another program -- the campaign is put in "
                 "place as soon as it is free", path.c_str());
            SetGuestSlotStatus("Another program is using the co-op save files. The host's "
                               "campaign loads as soon as it lets go of them.");
        }
        g_end_held = m;
        g_end_is_held = true;
        return;
    }
    g_end_is_held = false;
    // COMMIT. A rename inside one folder.
    for (const std::string& path : staged) {
        if (!CommitFile(path.c_str())) { ++failed; --written; }
    }
    // Replace, never merge: files this slot has and the host's does not go. The
    // slot is this campaign's own copy, so nothing else can be in it.
    int removed = 0;
    char pattern[MAX_PATH] = {};
    sprintf_s(pattern, sizeof(pattern), "%s\\*.json", dir);
    WIN32_FIND_DATAA fd{};
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (g_rx_files.count(fd.cFileName)) continue;
            char path[MAX_PATH] = {};
            sprintf_s(path, sizeof(path), "%s\\%s", dir, fd.cFileName);
            if (DeleteFileA(path)) ++removed;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    TagGuestSlot(slot, g_rx_campaign, g_rx_label);
    Logf("save transfer: wrote %d of %zu file(s) into co-op slot %d (%s, campaign "
         "%016llX \"%s\", %llu bytes, %d stale removed%s)",
         written, g_rx_files.size(), slot, reused ? "its existing copy" : "a free slot",
         static_cast<unsigned long long>(g_rx_campaign), g_rx_label,
         static_cast<unsigned long long>(total), removed, failed ? ", SOME FAILED" : "");
    g_rx_files.clear();
    if (failed) {
        // Part old, part new: not a campaign. Take away the one file that makes
        // a slot count as holding one, so nothing can load the mixture.
        for (const std::string& path : staged) UnstageFile(path.c_str());
        char game[MAX_PATH] = {};
        sprintf_s(game, sizeof(game), "%s\\persist.game.json", dir);
        DeleteFileA(game);
        Logf("save transfer: co-op slot %d could not be completed -- it is marked EMPTY so "
             "the half-written campaign cannot be loaded; rejoin to receive it again",
             slot + 1);
        char mine[400] = {};
        DlcMissingMsg m2{};
        ExplainFault(dir, total, mine, sizeof(mine), m2.text, sizeof(m2.text));
        SetGuestSlotStatus(mine);
        SetJoinProblem("THE HOST'S CAMPAIGN COULD NOT BE SAVED ON THIS PC", mine);
        SendDlcMissing(m2);
        JoinCannotLoad();
        return;
    }

    // THIS GAME'S MENU LISTS THE WRONG FOLDER. It read its save slots at launch,
    // from the campaigns this PC hosts, and became a guest afterwards (Join in the
    // panel): the slot numbers on its menu now describe other campaigns than the
    // ones in its joined-games folder. Loading through that list is the stale-menu
    // fault further down, guaranteed. One restart, and the new copy starts as a
    // guest with its own folder from the first file it reads.
    if (GuestSaveAreaAdoptedLate()) {
        char why[160] = {};
        sprintf_s(why, sizeof(why), "the host's campaign \"%s\" is in this game's own "
                  "joined-games folder now", g_rx_label);
        if (RestartGame(why, 3000 + slot)) return;
    }

    // CAN THIS GAME LOAD IT? Checked here, where the campaign exists and before
    // the join would load it -- never when connecting, because a campaign that
    // uses nothing either player is missing must not be blocked at the menu.
    {
        char why[200] = {};
        if (MissingDlcForCampaign(dir, why, sizeof(why))) {
            SetJoinProblem("MISSING DLC", why);
            SetGuestSlotStatus(why);
            DlcMissingMsg m{};
            strncpy_s(m.text, sizeof(m.text), why, _TRUNCATE);
            SendDlcMissing(m);
            JoinCannotLoad();
            Logf("save transfer: NOT joining -- %s", why);
            return;                       // the slot keeps the files; nothing loads
        }
        SetJoinProblem("", "");
        JoinCanLoad();
    }

    char status[200] = {};
    sprintf_s(status, sizeof(status), "The host's campaign \"%s\" is in co-op slot %d.",
              g_rx_label, slot + 1);
    SetGuestSlotStatus(status);
    SetSaveIsolationKeep(slot);

    // THE MENU'S LIST OF SAVES IS READ ONCE, AT LAUNCH. A guest that started with
    // this slot in the Hamlet, and then received the host's campaign standing in
    // a dungeon, loaded the dungeon save through that stale town entry: the game
    // began a town visit, rewrote persist.game.json as not-in-raid and deleted
    // the raid files -- measured byte for byte, the files on disk were the host's
    // right up to the load. The guest never reached the fight and the host waited
    // 90 s on every monster turn. The same join with the slot already in a
    // dungeon at launch went straight into the raid.
    //
    // So when the save arrives at the menu and moves the slot between town and
    // dungeon, restart once, as the join already does for a campaign that
    // arrived after the menu listed its slots. One restart per slot and direction.
    if (at_menu && old_raid >= 0 && new_raid >= 0 && old_raid != new_raid) {
        char why[160] = {};
        sprintf_s(why, sizeof(why), "the host's campaign moved co-op slot %d from %s to %s "
                  "after the menu had listed it", slot + 1, old_raid ? "a dungeon" : "the Hamlet",
                  new_raid ? "a dungeon" : "the Hamlet");
        RestartGame(why, 1000 + slot * 2 + new_raid);
    }

    // The join loads this slot. If the menu read its slots before the campaign
    // arrived, the join restarts the game once so the menu can see it.
    JoinSetProfile(slot);
}

} // namespace ddc

namespace ddc {
bool SaveTransferHeld() { return g_end_is_held; }

void PollSaveTransfer() {
    // Proof the instrument fires: once, the first time a save of this game's own is
    // seen queued on the storage thread.
    static bool seen_busy = false;
    if (!seen_busy && EngineSaveInFlight()) {
        seen_busy = true;
        Logf("save transfer: this game's save queue seen busy (the guard against leaving "
             "mid-save can see it)");
    }
    if (!g_end_is_held || EngineSaveInFlight()) return;
    const SaveEndMsg m = g_end_held;
    OnSaveEnd(m);
}
}  // namespace ddc
