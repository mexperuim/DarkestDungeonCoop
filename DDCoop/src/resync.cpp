// resync.cpp -- host side: refresh the guest's copy of the campaign.

#include "resync.h"
#include "mod_check.h"
#include "turn_dice_sync.h"
#include "load_memory.h"
#include "dd_offsets.h"
#include "hamlet_mirror.h"
#include "ini_gate.h"
#include "save_transfer.h"

#include <windows.h>
#include <cstdio>
#include <cstring>

#include "battle_probe.h"
#include "controller.h"
#include "coop_slots.h"
#include "game_state.h"
#include "join.h"
#include "prop_ask.h"
#include "log.h"
#include "save_isolation.h"
#include "net.h"
#include "seats.h"
#include "sync_barrier.h"

namespace ddc {
using namespace off;   // dd_offsets.h
namespace {

bool g_enabled = false;
int g_host_profile = -1;
int g_guest_profile = -1;
int g_last_state = -1;
unsigned long g_syncs = 0;
bool g_pending = false;
int g_pending_reason = 0;
ULONGLONG g_armed_at = 0;
// Hold the others still only when the save goes out (ResyncAfterNextSave).
bool g_hold_at_send = false;
// FIX DESYNC (or a guest arriving) during a fight, held until the fight ends.
bool g_fix_deferred = false;
char g_fix_why[96] = "";
// ...held only because the host's game had not saved this fight yet: it goes ahead
// as soon as it has (see the poll), not at the fight's end.
bool g_fix_unsaved = false;
// Who asked (each asker is already in the campaign targets): a held resync goes to
// them, not to every player -- the poll runs outside any message.
uint8_t g_fix_player = kNetAllPlayers;
// When the current fight began (file time), so "has the game saved THIS fight"
// can be asked of persist.raid.json. 0 outside a fight.
ULONGLONG g_fight_began = 0;
// Which reason WaitAndCopy last gave for not sending yet (WaitingFor), so each is
// said once per resync. A resync that waited silently held all three games still
// for good: nothing said what it was waiting for.
int g_wait_said = 0;

// The two moments worth copying at.
//
// NOT state 20. as_town_visit_finish is where embarking BEGINS, and the save on
// disk at that moment is still a town save -- the raid has not been built yet.
// Syncing there sent the guest a campaign standing in the Hamlet, and it duly
// loaded into the Hamlet while the host walked into a dungeon.
//
// as_raid_update (8) is the first state in which the raid genuinely exists and
// has been written: the save then carries raiddungeon, the party's position and
// the generated map. That is the state a guest must adopt to be in the same
// place.
//
// as_town_visit_start (18) covers entering a campaign and every return from a
// raid -- but not the 20 -> ... -> 18 bounce, which is the same visit.
bool InCampaignState(int s) { return (s >= 5 && s <= 20) || s == 26 || s == 27; }

bool IsResyncBoundary(int from, int to, int* reason) {
    // In the raid: the save now carries the dungeon, the map and the party's
    // position, which is what a guest must adopt to be in the same place.
    if (to == 8) { *reason = 1; return true; }

    // Back in town after a raid.
    //
    // This was missing, and the guest was left standing in a dungeon that no
    // longer existed while the host walked around the Hamlet. The "entered a
    // campaign" test below could never catch it: going from a raid to town does
    // not LEAVE the campaign, so nothing crosses into it.
    //
    // It matters as much as the embark. The raid is where the roster changes --
    // deaths, wounds, stress, loot, level-ups -- so the save the guest is holding
    // is at its most stale exactly here.
    if ((to == 18 || to == 19) && from >= 5 && from <= 17) {
        *reason = 2;
        return true;
    }

    // Entered a campaign at all. Keyed on CROSSING INTO a campaign rather than on one town state:
    // which state it lands in is the engine's business (it can skip as_town_visit_start).
    // NOT ON THE WAY INTO A DUNGEON. A campaign saved in a dungeon is entered through as_raid_start
    // (6) and, after the loading screen (25, which is not counted as in a campaign), through
    // as_raid_start_done_loading (7), then the raid itself (8). The raid boundary always follows
    // those two, so it alone sends: otherwise every guest would load the same save three times.
    if (!InCampaignState(from) && InCampaignState(to) && to != 8 && to != 6 && to != 7) {
        *reason = 0;
        return true;
    }
    return false;
}

// When was this profile last written?
//
// The state change and the save are not the same event: reaching as_raid_update
// says the raid exists in memory, not that it has reached disk. Copying on the
// state change alone races the writer, and a copy that wins that race hands the
// guest the PREVIOUS save -- which is how a town save was sent to a guest whose
// host was already in a dungeon.
//
// So the boundary only arms the sync; the copy waits until the files themselves
// have moved, and then settled.
// What a profile directory looks like right now: how many save files, when the
// newest was written, and which names they are.
//
// The name hash matters as much as the count. A save being rewritten can hold
// its count steady while the set changes, and a set that changed is a set that
// is still moving.
struct DirState {
    int count = 0;
    ULONGLONG newest = 0;
    unsigned hash = 0;
};

bool ScanProfile(const char* dir, DirState* out) {
    *out = DirState{};
    char pattern[MAX_PATH] = {};
    sprintf_s(pattern, sizeof(pattern), "%s\\*.json", dir);
    WIN32_FIND_DATAA fd{};
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        ULARGE_INTEGER t{};
        t.LowPart = fd.ftLastWriteTime.dwLowDateTime;
        t.HighPart = fd.ftLastWriteTime.dwHighDateTime;
        if (t.QuadPart > out->newest) out->newest = t.QuadPart;
        // Order-independent, so directory enumeration order cannot make an
        // unchanged set look changed.
        unsigned nh = 2166136261u;
        for (const char* c = fd.cFileName; *c; ++c) {
            nh = (nh ^ static_cast<unsigned char>(*c)) * 16777619u;
        }
        out->hash += nh;
        ++out->count;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return out->count > 0;
}

// Delete save files in `dst` that `src` no longer has.
//
// Without this a copy is a MERGE, and a merge is how the guest ended up loading
// a campaign that did not exist on either machine: fifteen fresh town files
// landed on top of eighteen older ones, three of which still said the party was
// in a raid. The guest loaded the mixture, went to as_raid_start while the host
// stood in the Hamlet, and died.
int PruneExtras(const char* src, const char* dst) {
    char pattern[MAX_PATH] = {};
    sprintf_s(pattern, sizeof(pattern), "%s\\*.json", dst);
    WIN32_FIND_DATAA fd{};
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int removed = 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        char probe[MAX_PATH] = {};
        sprintf_s(probe, sizeof(probe), "%s\\%s", src, fd.cFileName);
        if (GetFileAttributesA(probe) != INVALID_FILE_ATTRIBUTES) continue;
        char victim[MAX_PATH] = {};
        sprintf_s(victim, sizeof(victim), "%s\\%s", dst, fd.cFileName);
        if (DeleteFileA(victim)) ++removed;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return removed;
}

DirState g_last{};
ULONGLONG g_stable_since = 0;
bool g_save_first = false;        // a player joins between rooms: save before sending
ULONGLONG g_party_moved_at = 0;   // FILETIME of the last rank change outside a fight
bool g_waiting_noted = false;

ULONGLONG NowFileTime() {
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER t{};
    t.LowPart = ft.dwLowDateTime;
    t.HighPart = ft.dwHighDateTime;
    return t.QuadPart;
}

// Campaigns live in the co-op folder while the mod is installed.
bool SaveRoot(char* out, size_t cap) { return CoopRoot(out, cap); }

// Copy every *.json from one profile directory to another.
//
// Deliberately not a whole-directory copy: the profile also holds a `backup`
// subdirectory, and duplicating that would double the work and copy files the
// game rewrites on its own schedule. The save IS the json set.
//
// Failures are counted and reported rather than swallowed. A partial copy is the
// one outcome that must never pass silently -- it produces a guest campaign that
// half-loads, which is exactly the "save corrupted, had to load backup" failure
// this project has already caused once.
bool CopyProfile(const char* src, const char* dst, int* copied, int* failed) {
    *copied = 0;
    *failed = 0;
    CreateDirectoryA(dst, nullptr);

    char pattern[MAX_PATH] = {};
    sprintf_s(pattern, sizeof(pattern), "%s\\*.json", src);
    WIN32_FIND_DATAA fd{};
    HANDLE h = FindFirstFileA(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        char from[MAX_PATH] = {};
        char to[MAX_PATH] = {};
        sprintf_s(from, sizeof(from), "%s\\%s", src, fd.cFileName);
        sprintf_s(to, sizeof(to), "%s\\%s", dst, fd.cFileName);
        if (CopyFileA(from, to, FALSE)) ++(*copied);
        else ++(*failed);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return *copied > 0;
}

} // namespace

// FIX DESYNC -- and a guest arriving mid-campaign. Send the current save now
// and have the guest go to the main menu and rejoin: the same cure the Hamlet
// boundary applies, and the most reliable one there is, because a reloaded
// campaign cannot carry a divergence the save does not contain.
void ResyncNow(const char* why) {
    // FOR WHOM: the guest whose message or arrival this is (a FIX DESYNC press,
    // a newcomer), else everyone. A reload costs a guest ~15 s; the others are
    // in step and keep playing.
    ResyncNowFor(NetCurrentPlayer(), why);
}

static void WaitingFor(int code, const char* text) {
    if (g_wait_said == code) return;
    g_wait_said = code;
    Logf("resync: not sent yet -- %s", text);
}

// The game has written this fight to disk: the save a mid-fight reload needs. The
// engine saves at every turn's bs_save -- but only once the host's game knows its
// campaign slot and saves at all (a fight started by the -firstroombattle dev flag
// never did, and the host held everyone waiting for it, 2026-10-24).
static bool FightIsSaved() {
    char root[MAX_PATH] = {};
    const int slot = CurrentCampaignSlot();
    if (!g_fight_began || slot < 0 || !SaveRoot(root, sizeof(root))) return false;
    char path[MAX_PATH] = {};
    sprintf_s(path, sizeof(path), "%s\\profile_%d\\persist.raid.json", root, slot);
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fa)) return false;
    ULARGE_INTEGER t{};
    t.LowPart = fa.ftLastWriteTime.dwLowDateTime;
    t.HighPart = fa.ftLastWriteTime.dwHighDateTime;
    return t.QuadPart >= g_fight_began;
}

void ResyncNowFor(uint8_t player, const char* why, bool after_next_save) {
    if (!g_enabled || CurrentRole() != Role::Host) return;
    NetAddCampaignTarget(player);
    // NOT DURING A FIGHT. The save holds the battle as it was last written; a
    // guest reloading it resumes at that turn with that turn's dice while the
    // host is several turns on, and the two never line up again -- the guest
    // sat a minute behind and nobody was left controlling the monsters. So the
    // reload waits for the fight to end, when the save and the host agree.
    //
    // UNLESS THE FIGHT IS HELD STILL WHILE THE GUEST LOADS IT ([net]
    // mid_fight_join, on by default). The game writes its save after nearly
    // every action (measured: every 1-6 s through a whole battle), so the save
    // on disk is the fight as it stands, not as it began. What broke the first
    // attempt was the host playing on for the ~15 s the guest took to load. The
    // barrier stops that: input is held and every turn waits -- monster turns
    // for the guest, the host's heroes for a click the barrier will not let
    // through -- so the host is still on the same turn when the guest arrives,
    // and the guest takes the host's action count as its own (AdoptHostClock).
    static int mid_fight = -1;
    if (mid_fight < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        mid_fight = static_cast<int>(DdcIniInt("net", "mid_fight_join", 1, ini));
    }
    // NOT A FIGHT THE GAME HAS NOT SAVED. Holding the fight still only works because
    // the save on disk already holds it; with none, the hold waited for a save that
    // could not come (the fight stands still, so no bs_save) and every game stood
    // frozen. The reload then waits for the fight's end, like mid_fight_join=0.
    const bool unsaved = BattleIsLive() && mid_fight > 0 && !FightIsSaved();
    if (BattleIsLive() && (mid_fight <= 0 || unsaved)) {
        if (!g_fix_deferred) {
            Logf(unsaved ? "resync: %s -- during a fight the host's game has not saved yet, so "
                           "it cannot be sent; the guest reloads when this fight ends"
                         : "resync: %s -- during a fight; the guest reloads when this fight ends",
                 why);
        }
        g_fix_deferred = true;
        g_fix_unsaved = unsaved;
        g_fix_player = player;
        strncpy_s(g_fix_why, why, _TRUNCATE);
        return;
    }
    // AFTER THE NEXT SAVE, out of a fight: no hold yet -- the host must be free to
    // walk on, or its game never writes the save this waits for. The hold starts
    // when the save goes out (WaitAndCopy).
    const bool later = after_next_save && !BattleIsLive();
    if (later) {
        g_hold_at_send = true;
    } else if (BattleIsLive()) {
        BarrierEngageForReload("the other player is reloading this fight");
        Logf("resync: %s -- during a fight; holding the fight still while the guest "
             "loads it", why);
    } else if (CurrentGameState() == 8) {
        // IN THE DUNGEON, the host must not walk on while a guest loads: on
        // 2026-10-04 the host reached a fight and played four turns while Player 3
        // was still loading; it arrived to a fight with a monster already dead, and
        // its monster numbering paired wrongly from then on.
        BarrierEngageForReload("another player is loading into the dungeon");
    } else if (CurrentGameState() == 19) {
        // IN THE HAMLET, likewise: a purchase made while a guest reloads would be
        // missing from the save it is loading, and its estate would differ again
        // the moment it arrived (hamlet_mirror.cpp checks the estate).
        BarrierEngageForReload("another player is loading the Hamlet");
    }
    g_fix_deferred = false;
    if (!InCampaignState(CurrentGameState())) {
        Logf("resync: %s -- the host is not in a campaign yet (menu or loading); "
             "the next boundary sends the save", why);
        return;
    }
    g_pending = true;
    g_pending_reason = 3;
    g_save_first = !later && !BattleIsLive() && CurrentGameState() == 8;
    g_armed_at = later ? NowFileTime() : 0;   // else any file qualifies, once the set is stable
    g_last = DirState{};
    g_stable_since = 0;
    g_waiting_noted = false;
    g_wait_said = 0;
    if (later) {
        Logf("resync: %s -- sending the host's next save (the current one predates it); "
             "the host plays on until its game writes one", why);
    } else {
        Logf("resync: %s -- sending the current save; the guest will return to the "
             "main menu and rejoin", why);
    }
}

void ResyncAfterNextSave(const char* why) {
    ResyncNowFor(NetCurrentPlayer(), why, true);
}

void NotePartyReordered() {
    if (CurrentRole() != Role::Host) return;
    g_party_moved_at = NowFileTime();
}

#ifdef DDCOOP_DEV
// DEVELOPER TESTS, a guest. [diag] test_save_while_loading=1: asks for the host's campaign once while it
// is loading one, so that the save arrives in the middle of that. test_stuck_loading=1: a load asked for
// during a fight never finishes here (the game is told over and over that it is not done).
void TestWhileLoading() {
    // test_quit_on_turn=1: this player's game dies in the middle of their own hero's turn.
    static int quit = -1;
    if (quit < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        if (char* slash = strrchr(ini, '\\')) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        quit = static_cast<int>(DdcIniInt("diag", "test_quit_on_turn", 0, ini));
    }
    if (quit > 0 && CurrentRole() == Role::Guest && BattleIsLive() && BattleAtDecision() && DecisionClock() > 1) {
        const ControllerTable& t = BattleControllers();
        const ActorSlot* cur = t.count() > 0 ? t.Current(CurrentBattle()) : nullptr;
        if (cur && cur->is_hero && cur->controller == Controller::Local) {
            Logf("resync: DEVELOPER TEST -- this game dies during %s's turn", cur->name);
            TerminateProcess(GetCurrentProcess(), 1);
        }
    }
    static int save = -1, stuck = 0;
    if (save < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        if (char* slash = strrchr(ini, '\\')) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        save = static_cast<int>(DdcIniInt("diag", "test_save_while_loading", 0, ini));
        stuck = static_cast<int>(DdcIniInt("diag", "test_stuck_loading", 0, ini));
    }
    if (CurrentRole() != Role::Guest) return;
    const int state = CurrentGameState();
    if (save > 0 && state == 2 && NetPeerConnected()) {
        save = 0;
        Logf("resync: DEVELOPER TEST -- asking for the host's campaign while this game is loading it");
        SendResyncRequest(ResyncReason::Test);
    }
    static bool fought = false;
    fought = fought || BattleIsLive();
    if (stuck > 0 && fought && (state == 2 || state == 6 || state == 25)) {
        const uintptr_t at = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + off::kGlobal_LoadComplete;
        // 1: for good. Anything else: for that many seconds.
        static DWORD since = 0;
        static bool loaded = false;      // the game's own word that it was done, kept back until then
        if (!since) {
            since = GetTickCount();
            Logf("resync: DEVELOPER TEST -- this load never finishes");
        }
        if (stuck > 1 && GetTickCount() - since > stuck * 1000u) {
            stuck = 0;
            Logf("resync: DEVELOPER TEST -- ...or does, after all");
            __try {
                if (loaded) *reinterpret_cast<volatile unsigned char*>(at) = 1;
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            return;
        }
        __try {
            if (*reinterpret_cast<volatile unsigned char*>(at)) loaded = true;
            *reinterpret_cast<volatile unsigned char*>(at) = 0;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
    }
}
#endif

// DEVELOPER TEST ONLY ([diag] test_fix_desync_s=N in the guest's ini): the guest
// presses FIX DESYNC once, N seconds after reaching the dungeon, so the whole
// request -> re-sync -> rejoin round trip can run by itself.
void PollTestFixDesync() {
    static int secs = -1;
    static int fight_secs = 0;
    if (secs < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        secs = static_cast<int>(DdcIniInt("diag", "test_fix_desync_s", 0, ini));
        fight_secs = static_cast<int>(DdcIniInt("diag", "test_fix_desync_fight", 0,
                                                            ini));
    }
#ifdef DDCOOP_DEV
    TestWhileLoading();
#endif
    static DWORD in_raid_since = 0;
    static bool done = false;
    if (done || CurrentRole() != Role::Guest || !NetPeerConnected()) return;
    // [diag] test_fix_desync_fight=N: N seconds into the first fight instead --
    // the mid-fight reload, with the host held while the guest loads.
    if (fight_secs > 0) {
        static DWORD fight_since = 0;
        if (!BattleIsLive()) { fight_since = 0; return; }
        if (!fight_since) { fight_since = GetTickCount(); return; }
        if (GetTickCount() - fight_since < static_cast<DWORD>(fight_secs) * 1000) return;
        done = true;
        Logf("resync: DEVELOPER TEST -- the guest presses FIX DESYNC during the fight");
        SendResyncRequest(ResyncReason::Test);
        return;
    }
#ifdef DDCOOP_DEV
    // [diag] test_fix_desync_at=N: at the first choice after N decisions of a fight -- by then units have acted,
    // and what they did to themselves and to others has to come back with the load.
    static int at = -1;
    if (at < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        if (char* slash = strrchr(ini, '\\')) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        at = static_cast<int>(DdcIniInt("diag", "test_fix_desync_at", 0, ini));
    }
    if (at > 0) {
        if (!BattleIsLive() || !BattleAtDecision() || DecisionClock() < static_cast<unsigned long>(at)) return;
        done = true;
        Logf("resync: DEVELOPER TEST -- the guest presses FIX DESYNC during the fight, after %lu decisions", DecisionClock());
        SendResyncRequest(ResyncReason::Test);
        return;
    }
#endif
    if (secs <= 0) return;
    if (CurrentGameState() != 8) {
        in_raid_since = 0;
        return;
    }
    if (!in_raid_since) {
        in_raid_since = GetTickCount();
        return;
    }
    if (GetTickCount() - in_raid_since < static_cast<DWORD>(secs) * 1000) return;
    done = true;
    Logf("resync: DEVELOPER TEST -- the guest presses FIX DESYNC");
    SendResyncRequest(ResyncReason::Test);
}

void OnGuestConnected() {
    ResyncNow("a guest connected while the host is in a campaign");
}

void InstallResync(int enabled, int host_profile, int guest_profile) {
    g_enabled = enabled != 0;
    g_host_profile = host_profile;
    g_guest_profile = guest_profile;
    if (!g_enabled) return;
    if (SaveTransferOn()) {
        // The save travels over the connection and the guest picks its own
        // co-op slot, so there is no guest slot to name here.
        Logf("resync ON  -- the host sends whichever campaign it has loaded, at "
             "campaign entry, embark, the Hamlet return and FIX DESYNC");
        return;
    }
    if (host_profile < 0 || guest_profile < 0 || host_profile == guest_profile) {
        g_enabled = false;
        Logf("resync OFF -- host profile %d and guest profile %d are not a usable "
             "pair. Copying a profile onto itself would be destructive, and "
             "copying from an unnamed one is undefined",
             host_profile, guest_profile);
        return;
    }
    Logf("resync ON  profile_%d -> profile_%d, at campaign entry and embark; "
         "each copy replaces the guest's save set, deletions included",
         host_profile, guest_profile);
}

void WaitAndCopy();

bool ResyncDeferred() { return g_fix_deferred; }
int ResyncGuestProfile() { return g_guest_profile; }

void PollResync() {
    if (!g_enabled) return;
    if (CurrentRole() != Role::Host) return;

    if (BattleIsLive() != (g_fight_began != 0)) {
        g_fight_began = BattleIsLive() ? NowFileTime() : 0;
    }

    // HELD FOR A SAVE THAT HAS NOW BEEN WRITTEN. A guest whose corridor
    // fight never started asks at the fight's first frame, before the host's game
    // has saved it; the engine saves it a few seconds later (bs_save, before the
    // first turn). Waiting for the fight's END instead froze all three games: the
    // first turn belonged to a hero of the guest that was not in the fight, so the
    // fight could not end. The fight is on disk now -- the mid-fight reload can go.
    if (g_fix_deferred && g_fix_unsaved && BattleIsLive() && NetPeerConnected() &&
        FightIsSaved()) {
        char why[128] = {};
        sprintf_s(why, sizeof(why), "%s (held until the host's game saved this fight)",
                  g_fix_why);
        g_fix_deferred = false;
        g_fix_unsaved = false;
        ResyncNowFor(g_fix_player, why);
    }
    if (g_fix_deferred && !BattleIsLive() && NetPeerConnected()) {
        char why[128] = {};
        sprintf_s(why, sizeof(why), "%s (held until the fight ended)", g_fix_why);
        g_fix_deferred = false;
        g_fix_unsaved = false;
        ResyncNowFor(g_fix_player, why);
    }

    // Every frame: an armed sync is waiting on the game to finish writing, which
    // happens well after the state change that armed it.
    WaitAndCopy();

    const int now = CurrentGameState();
    if (now < 0) return;
    const int from = g_last_state;
    if (now == from) return;
    g_last_state = now;
    if (from < 0) return;              // first observation is not a transition

    int reason = 0;
    if (!IsResyncBoundary(from, now, &reason)) return;
    if (!NetPeerConnected()) return;
    NetAddCampaignTarget(kNetAllPlayers);      // a boundary is for everyone

    // Arm, do not copy. The copy happens in WaitAndCopy once the save has
    // actually landed on disk.
    g_pending = true;
    g_pending_reason = reason;
    g_armed_at = NowFileTime();
    // A CAMPAIGN LOADED INTO THE HAMLET IS ALREADY ON DISK. Loading
    // writes nothing, so "wait for a save newer than the arm" waited for good and
    // the guests never got the campaign -- a host starting a session from a
    // campaign standing in the Hamlet, the usual way to start one. What was just
    // loaded is the state; any file qualifies once the set is stable, as for a
    // FIX DESYNC.
    if (reason == 0 && now != 8) g_armed_at = 0;
    g_last = DirState{};
    g_stable_since = 0;
    g_waiting_noted = false;
    g_wait_said = 0;

    // HOLD FROM THE ARM, not from the copy.
    //
    // The copy waits for the game to finish writing its save, which is a second
    // or so, and the guest then needs ~12 more to reload. Engaging only after
    // the copy threw that head start away: in one run the host was already in a
    // battle 13 seconds before the barrier engaged, and the guest arrived 25
    // seconds after the fight had started.
    if (reason == 1) {
        BarrierEngage("the guest is loading into the dungeon");
    } else {
        // THE HAMLET TOO (2026-12-09: "pause the host's hamlet when the guests are loading in
        // ... that way, the host doesnt make big changes"). Back in town after an expedition
        // (reason 2) or a campaign loaded into the Hamlet (reason 0), every guest leaves to load the
        // host's save -- ~16 s in which the host could buy, recruit or embark, and the guests
        // arrived to an estate that was already different. Held as for a reload: released once the
        // guests have left and are back (F10 ends it; a guest that disconnects is not waited for).
        BarrierEngageForReload("the other players are loading the Hamlet");
    }
    Logf("resync: armed by state %d -> %d (%s); waiting for the save to be "
         "written before copying",
         from, now,
         reason == 1 ? "host is in the raid"
                     : reason == 2 ? "host returned to town"
                                   : "host entered a campaign");
}

void WaitAndCopy() {
    if (!g_pending) return;

    char root[MAX_PATH] = {};
    if (!SaveRoot(root, sizeof(root))) {
        WaitingFor(1, "the co-op save folder cannot be found");
        return;
    }
    // The campaign the host actually has loaded, whichever slot it is in; the
    // ini's host_profile only if the game cannot say.
    const int loaded = CurrentCampaignSlot();
    const int host_slot = loaded >= 0 ? loaded : g_host_profile;
    if (host_slot < 0) {
        WaitingFor(2, "the host's game does not say which save slot it has loaded");
        return;
    }
    if (!SaveTransferOn() && host_slot == g_guest_profile) {
        Logf("resync: the host has the guest's slot loaded -- not copying it onto itself");
        g_pending = false;
        return;
    }
    char src[MAX_PATH] = {};
    char dst[MAX_PATH] = {};
    sprintf_s(src, sizeof(src), "%s\\profile_%d", root, host_slot);
    sprintf_s(dst, sizeof(dst), "%s\\profile_%d", root, g_guest_profile);

    // Two conditions, both required.
    //
    // NEWER THAN THE ARM: the save on disk must have been written after the boundary fired, or it
    // is the previous one.
    //
    // SETTLED: Darkest writes ~17 files per save, and copying part way through gives a torn set.
    // Waiting for the newest write to stop moving avoids that.
    //
    // A SAVE IS A SET, NOT A PILE OF FILES. A profile in a dungeon holds persist.raid, persist.map
    // and persist.loading_screen on top of the town's files, and coming home DELETES those three. A
    // copy that only ever writes would leave them behind, still saying "you are in a dungeon", and
    // the guest would load the mixture and crash. The destination has to be made to MATCH, which
    // means deleting as well as writing.
    //
    // Counting files cannot tell this apart from a half-written save and must not try: the town's
    // files are complete in town and short in a dungeon. Only the set is checked.
    // SAVED NOW, not a room ago. In the dungeon the save on disk is from the last tile or room: a
    // buff from a camping skill, a curio or an item since then is not in it. So the game saves
    // first -- its own save, which it also makes on every tile, at camp and after loot. The barrier
    // holds the host already, and the checks below wait until the files are written.
    if (g_save_first) {
        g_save_first = false;
        if (DungeonStandsStill()) {
            bool ok = true;
            __try {
                reinterpret_cast<void (*)()>(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + kSaveGame)();
            } __except (EXCEPTION_EXECUTE_HANDLER) { ok = false; }
            Logf(ok ? "resync: the host's game saved first, so that everything up to now is in it"
                    : "resync: the game's save raised an exception -- sending the last one");
            g_last = DirState{};
            return;
        }
        Logf("resync: something is open on the host's screen -- sending the save as it is");
    }

    DirState now{};
    if (!ScanProfile(src, &now)) {
        WaitingFor(3, "the host's save folder holds no save files");
        return;
    }

    // A LOST EXPEDITION SAVES EARLY. When the whole party dies, the game writes
    // the complete town save at the results screen (as_raid_finish) -- a minute
    // or more before the Hamlet appears -- and writes nothing that matters on
    // arrival. Seen 2026-09-24 17:29: persist.game.json at :29:15, armed at
    // :30:27, and the resync waited for a newer one forever. During a raid every
    // save says "in a dungeon", so a town return whose save ALREADY says "in the
    // Hamlet" can only hold a save written after the raid ended: use it.
    char game_json[MAX_PATH] = {};
    sprintf_s(game_json, sizeof(game_json), "%s\\persist.game.json", src);
    const bool town_save_early = g_pending_reason == 2 && SaveFileInRaid(game_json) == 0;
    if (now.newest < g_armed_at && !town_save_early) {
        WaitingFor(4, "the game has not written a save since this resync began");
        return;
    }

    // THE SAVE THAT SAYS WHERE THE PARTY IS MUST BE THE NEW ONE.
    //
    // Coming home is written in two phases: most files at as_raid_finish,
    // then persist.game / roster / town / progression about 13 seconds AFTER
    // the Hamlet appears. "Any file newer than the boundary, then a quiet
    // second" passed in the gap between them, so the guest received a
    // persist.game.json still describing the dungeon, loaded into
    // as_raid_start while the host stood in the Hamlet, and died -- twice.
    // persist.game.json is rewritten by every save and carries the location,
    // so nothing goes out until it has been.
    if (!town_save_early) {
        char game[MAX_PATH] = {};
        sprintf_s(game, sizeof(game), "%s\\persist.game.json", src);
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if (!GetFileAttributesExA(game, GetFileExInfoStandard, &fa)) return;
        ULARGE_INTEGER t{};
        t.LowPart = fa.ftLastWriteTime.dwLowDateTime;
        t.HighPart = fa.ftLastWriteTime.dwHighDateTime;
        if (t.QuadPart < g_armed_at) {
            if (!g_waiting_noted) {
                g_waiting_noted = true;
                Logf("resync: waiting for persist.game.json -- the game has not "
                     "written the save that says where the party is yet");
            }
            return;
        }
    }

    // STABLE: the same set as the previous poll, AND the engine's own save queue
    // empty (hamlet_mirror EngineSaveInFlight: the storage thread's command deques).
    // This was "unchanged for a full second, newest file a second old" -- a guess at
    // how long the engine takes to write; the queue says when it has finished.
    if (now.count != g_last.count || now.hash != g_last.hash ||
        now.newest != g_last.newest) {
        g_last = now;
        g_stable_since = NowFileTime();
        return;
    }
    if (EngineSaveInFlight()) return;
    if (town_save_early && !g_waiting_noted) {
        g_waiting_noted = true;
        Logf("resync: the town save was already written at the results screen (a lost "
             "expedition saves early) -- sending that one");
    }

    // A HALLWAY RANK SWAP IS NOT IN THE SAVE YET. Seen 2026-09-12 23:34: Reynauld
    // moved at :37, the guest asked for the campaign at :37, the host sent at :38 --
    // and the engine only wrote the new order at :43, on entering the next room.
    // The guest reloaded the old order and asked again 30 s later. Wait for a save
    // newer than the swap, for at most 20 s (a party standing still saves nothing).
    if (g_party_moved_at && now.newest < g_party_moved_at) {
        const ULONGLONG kMaxWait = 200000000ULL;   // 20 s in 100 ns units
        if (NowFileTime() - g_party_moved_at < kMaxWait) {
            static ULONGLONG noted = 0;
            if (noted != g_party_moved_at) {
                noted = g_party_moved_at;
                Logf("resync: a hero changed rank since the last save -- waiting for the "
                     "game to save the new order before sending");
            }
            return;
        }
        Logf("resync: the game has not saved since the rank change (20 s) -- sending "
             "anyway; the party order may still differ");
    }
    g_party_moved_at = 0;

    // A FIGHT MID-ACTION HAS NOT SAVED IT YET. The engine writes the battle at
    // bs_save, a few seconds after an action's dice. A guest that connected
    // during Renold's attack got the save from before it and landed a turn
    // behind (2026-09-12 23:00). At a skill or target choice every earlier turn
    // has been written, and the barrier keeps the fight there.
    //
    // AND THE FIGHT MUST BE STANDING STILL THERE, not passing through:
    // a monster the game plays, or a turn whose decision had already arrived, went
    // on to act AFTER the save had gone, and the player came back one turn behind.
    // The hold stops the next turn at its choice (HoldTurnWhileLoading, the turn
    // gate); the save goes out from there.
    if (BattleIsLive() && !BattleStandsStill()) {
        static ULONGLONG noted = 0;
        if (noted != g_stable_since) {
            noted = g_stable_since;
            Logf("resync: a turn is still being played -- the save goes out when the fight "
                 "stands still at the next choice, so it includes that action");
        }
        return;
    }

    if (CampaignModsMissing()) {
        static bool said = false;
        if (!said) {
            said = true;
            Logf("resync: not sent -- this game loaded the campaign without all of its mods; the guests "
                 "would play another fight");
        }
        return;
    }

    int copied = 0, failed = 0;
    bool ok = false;
    int pruned = 0;
    // Only the guests it is for (NetAddCampaignTarget) get the campaign and the
    // order to reload it; the mask is put back at every way out below.
    // The hold a ResyncAfterNextSave put off: from here the guest is loading.
    if (g_hold_at_send) {
        g_hold_at_send = false;
        if (BattleIsLive()) BarrierEngageForReload("the other player is reloading this fight");
        else if (CurrentGameState() == 8) BarrierEngageForReload("another player is loading into the dungeon");
    }
    const uint8_t targets = NetTakeCampaignTargets();
    const uint8_t old_mask = NetSetSendMask(targets);
    if (targets != kNetAllPlayers) {
        char who[64] = {};
        for (uint8_t p = 1; p < kMaxPlayers; ++p) {
            if (!(targets & (1u << p))) continue;
            if (who[0]) strcat_s(who, ", ");
            strcat_s(who, PlayerName(p));
        }
        Logf("resync: this campaign goes to %s only", who);
    }
    TurnDiceWithSave();
    LoadMemoryWithSave();
    if (SaveTransferOn()) {
        // Over the connection, so a guest on another PC gets it too. The
        // guest writes and prunes its own slot once the whole set arrives.
        char estate[64] = {};
        const uint64_t campaign = HostCampaignId(host_slot, estate, sizeof(estate));
        const int streamed = StreamProfile(src, campaign, estate);
        ok = streamed >= 0;
        copied = streamed < 0 ? 0 : streamed;
    } else {
        ok = CopyProfile(src, dst, &copied, &failed);
        pruned = PruneExtras(src, dst);
    }
    if (pruned) {
        Logf("resync: removed %d stale file(s) from profile_%d that profile_%d "
             "no longer has -- a copy must replace the campaign, not merge into it",
             pruned, g_guest_profile, host_slot);
    }
    if (!ok || failed || copied != now.count) {
        Logf("resync: copying profile_%d -> profile_%d %s (%d copied, %d FAILED) "
             "-- not telling the guest to adopt a half-written campaign",
             host_slot, g_guest_profile, ok ? "was incomplete" : "failed",
             copied, failed);
        NetSetSendMask(old_mask);
        g_pending = false;
        g_waiting_noted = false;
        g_wait_said = 0;
        return;
    }
    g_waiting_noted = false;
    g_wait_said = 0;

    ++g_syncs;
    g_pending = false;
    Logf(SaveTransferOn()
             ? "resync #%lu: %s -- sent %d save file(s) from profile_%d over the "
               "connection (guest slot: its own choice, %d = none named here), telling "
               "the guest to adopt it"
             : "resync #%lu: %s -- copied %d save file(s) profile_%d -> profile_%d, "
               "telling the guest to adopt it",
         g_syncs,
         g_pending_reason == 1 ? "host is in the raid"
         : g_pending_reason == 2 ? "host returned to town"
         : g_pending_reason == 3 ? "desync fix / guest joined mid-campaign"
                                 : "host entered a campaign",
         copied, host_slot, g_guest_profile);

    // HOLD ONLY WHERE ACTING WOULD DIVERGE THE TWO GAMES.
    //
    // That means in the dungeon, and only there. The first version held on every
    // boundary, including campaign entry -- which parked the host on the quest
    // screen for the full 45-second timeout, unable to click, for no benefit at
    // all: walking around the Hamlet or sitting at a loading screen diverges
    // nothing the next re-sync would not fix anyway.
    //
    // The case that DOES need it is the raid: the host walked on during a
    // re-sync, entered a corridor fight the guest never saw, and the two ended up
    // in one battle with different surprise state. That is unrecoverable once it
    // has happened, so it is worth taking input away for.
    //
    // Taking a player's game away is the most user-hostile thing this mod does.
    // Doing it where it buys nothing is worse than not doing it at all.
// (the barrier was engaged when the boundary armed, above)

    ResyncMsg m{};
    m.reason = g_pending_reason;
    m.profile = g_guest_profile;
    m.fight_turn = BattleSavedTurnPlace();
    SendResync(m);
    NetSetSendMask(old_mask);
}

} // namespace ddc
