// join.cpp -- the guest enters the host's campaign by itself.

#include "join.h"
#include "mem.h"
#include "save_transfer.h"
#include "ini_gate.h"
#include "remote.h"

#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "controller.h"
#include "coop_slots.h"
#include "dd_offsets.h"
#include "game_state.h"
#include "drag_watch.h"
#include "log.h"
#include "frame_hook.h"
#include "net.h"
#include "hamlet_mirror.h"

namespace ddc {
using namespace off;   // dd_offsets.h
namespace {

int g_mode = 0;
bool g_host_autoload = false;   // developer test: the HOST loads its own slot


// WHICH STATE TO ASK FOR, and why it is not 1.
//
// The first attempt wrote 1 (as_process_profile) directly, because that is the
// state whose body calls LoadProfile(). It hung the game outright: the log
// stopped on the very frame of the write -- no further ticks, no further frames
// -- while the process went on burning a full core. Nothing came back from
// case 1.
//
// The reason is in the route the engine takes itself:
//
//     23 as_fe_flow_update -> 24 as_fe_flow_finish -> 1 as_process_profile
//
// State 24 is the front end FINISHING. Jumping straight to 1 skipped that, so
// campaign systems were built underneath a front end that was still standing.
//
// So ask for 24 and let the engine walk its own path from there. That is the
// rule this codebase keeps coming back to: the value the mod writes should be
// one the engine chooses for itself to reach the same place, and 24 is the only
// one of the two that a front end is ever in.
int g_join_state = 24;
int g_profile = -1;   // which profile_N this guest is allowed to load

// A HANG CANNOT REPORT ITSELF. The verdict below runs on the game thread, so if
// the write wedges that thread there is no verdict -- the log simply stops. That
// silence is the signal, and it is read from outside rather than from in here.
bool g_ready_seen = false;     // everything the load needs was there one frame ago
bool g_rejoin_pending = false;
bool g_leaving = false;
bool g_fired = false;
int g_state_at_fire = -1;
DWORD g_fired_at = 0;
bool g_verdict = false;

// The states a campaign actually lives in. Reaching any of them means the load
// worked; this is what the attempt is judged against rather than "did not
// crash".
bool InCampaign(int s) {
    return (s >= 5 && s <= 20) || s == 26 || s == 27;
}

// The front end, idle. The engine's own path out of here is 23 -> 24 -> 1, so
// this is the only place it is safe to ask for 1: anywhere else and the campaign
// systems state 1 CREATES would be created a second time.
bool AtIdleFrontEnd(int s) { return s == 23 || s == 24; }

// The campaign the engine will load, by name.
//
// Darkest::LoadGameAndPickState reads it as a C string at Darkest+1 and bounds
// it with strnlen(_Str1, 0x80), so 128 bytes is the engine's own limit. Copied
// out defensively and forced to printable, because this value is the ONLY thing
// standing between a join and somebody else's save.
bool ReadProfileName(char* out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = 0;
    const uintptr_t darkest = DarkestInstance();
    if (!darkest) return false;

    const uintptr_t field = darkest + 1;
    char raw[129] = {};
    if (IsBadReadPtr(reinterpret_cast<void*>(field), sizeof(raw) - 1)) return false;
    __try {
        memcpy(raw, reinterpret_cast<const void*>(field), sizeof(raw) - 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    raw[sizeof(raw) - 1] = 0;
    for (size_t i = 0; i < sizeof(raw) - 1; ++i) {
        if (!raw[i]) break;
        if (raw[i] < 0x20 || raw[i] > 0x7E) { raw[i] = 0; break; }
    }
    strncpy_s(out, cap, raw, _TRUNCATE);
    return true;
}

// Find the save slot whose campaign is `want`, and return its index.
//
// BY NAME, NEVER BY POSITION. The whole danger in this feature is loading
// somebody else's campaign, and an index is only meaningful relative to a list
// whose order nothing guarantees -- profiles get deleted, and the list shifts.
// The name is the campaign's identity, so the slot is found by matching it and
// the search fails rather than falls back.
//
// Returns -1 if the front end is not readable or no slot carries that name.
// BOTH NAMING SCHEMES, because the engine has two.
//
// ClearSlot picks the name from the storage-mode flag:
//     "steam_profile_%d" when saves live in Steam storage,
//     "profile_%d"       when they live in Documents\Darkest.
// A join that knows only the Steam form refuses every slot the moment local
// saves are switched on -- which is exactly what happened the first time this
// ran in local mode, with the right campaign sitting there occupied and
// readable. So match either.
bool NameMatches(const char* name, int profile) {
    char a[64] = {};
    char b[64] = {};
    sprintf_s(a, sizeof(a), "steam_profile_%d", profile);
    sprintf_s(b, sizeof(b), "profile_%d", profile);
    return strcmp(name, a) == 0 || strcmp(name, b) == 0;
}

int FindSlotForCampaign(int profile) {
    if (profile < 0) return -1;
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (!base) return -1;

    uintptr_t fe = 0;
    if (!SafeCopy(base + off::kGlobal_FrontEnd, &fe, sizeof(fe)) || !fe) return -1;
    uintptr_t records = 0;
    if (!SafeCopy(fe + off::kFrontEnd_SaveRecords, &records, sizeof(records)) || !records) {
        return -1;
    }

    for (int i = 0; i < off::kSaveRecord_MaxScan; ++i) {
        const uintptr_t rec = records + static_cast<size_t>(i) * off::kSaveRecord_Stride;
        char name[80] = {};
        if (!SafeCopy(rec + off::kSaveRecord_Name, name, sizeof(name) - 1)) break;
        name[sizeof(name) - 1] = 0;
        for (size_t k = 0; k < sizeof(name) - 1; ++k) {
            if (!name[k]) break;
            if (name[k] < 0x20 || name[k] > 0x7E) { name[k] = 0; break; }
        }
        // THE NAME ALONE PROVES NOTHING.
        //
        // Every slot is named "steam_profile_<i>" whether or not a campaign
        // exists there -- the list is a fixed enumeration, not a directory
        // listing. Matching the name got the right INDEX and still produced a
        // new game, so the record must carry more: an occupied slot should
        // differ from an empty one somewhere in these bytes.
        //
        // Printing the region and a slice of the record for every slot makes
        // that difference visible by comparison -- slot 5 is known to load, so
        // whatever it has that slot 6 lacks is the answer.
        char region[40] = {};
        if (SafeCopy(rec + off::kSaveRecord_Region, region, sizeof(region) - 1)) {
            region[sizeof(region) - 1] = 0;
            for (size_t k = 0; k < sizeof(region) - 1; ++k) {
                if (!region[k]) break;
                if (region[k] < 0x20 || region[k] > 0x7E) { region[k] = 0; break; }
            }
        }
        // OCCUPANCY IS A FLAG, NOT A NAME.
        //
        // Every slot carries "steam_profile_<i>" whether or not a campaign is
        // there, because ClearSlot WRITES that name while emptying the record
        // (FUN_1404142c0: memset the 0xC10 record, put the name at +0x00 and
        // +0x20, clear +0x145). Matching the name therefore matched empty slots
        // just as happily as full ones -- which is how the join selected a slot
        // and still produced a new game.
        //
        // The engine's own test is the byte at +0x145: SetEnvelopesStates checks
        // `record[0x145] != 0` before treating a slot as having a campaign. That
        // is the question worth asking.
        unsigned char occupied = 0;
        SafeCopy(rec + kSaveSlot_Occupied, &occupied, 1);
        if (name[0]) {
            LogV("   slot %d = \"%s\"  occupied[+0x145]=%u  region=\"%s\"", i, name,
                 occupied, region[0] ? region : "<empty>");
        }
        if (name[0] && occupied && NameMatches(name, profile)) return i;
    }
    return -1;
}

// THE MENU'S SLOTS, READ AGAIN. It reads them when it is built -- before the host's save came -- and
// leaving it puts what it read into the campaign: the mods of whatever was in that slot before. The
// game then saves that list, so the next start began without the mods too. By the engine's own
// function, on the menu at rest, as the engine does after a campaign is deleted.
void ReadSaveSlotsAgain() {
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    uintptr_t fe = 0;
    unsigned char starts[sizeof(off::kReadSaveSlots_Starts)] = {};
    if (!base || !SafeCopy(base + off::kGlobal_FrontEnd, &fe, sizeof(fe)) || !fe ||
        !SafeCopy(base + off::kFnReadSaveSlots, starts, sizeof(starts)) ||
        memcmp(starts, off::kReadSaveSlots_Starts, sizeof(starts)) != 0) {
        Logf("join: the menu's save slots could not be read again -- the campaign may load with the mods "
             "of the save that was in this slot before");
        return;
    }
    __try {
        reinterpret_cast<void (*)(uintptr_t)>(base + off::kFnReadSaveSlots)(fe);
        MenuListsJoinedGames();
        Logf("join: the menu has read its save slots again, with the host's save in them");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("join: reading the menu's save slots again raised an exception");
    }
}

// HAS THE MENU READ ITS SAVE SLOTS YET?
//
// On a slow start the front end is still building its save-record list when the
// menu state is reached. Every record then reads as garbage -- `slot 14 = """3"wwww"  occupied=221` -- so a campaign
// sitting in the folder is reported as "no OCCUPIED save slot" and the join
// refuses for good. The engine writes "profile_N" (or "steam_profile_N") into
// every record it has built, so one such name is proof the list is real.
bool SaveRecordsReady() {
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (!base) return false;
    uintptr_t fe = 0;
    if (!SafeCopy(base + off::kGlobal_FrontEnd, &fe, sizeof(fe)) || !fe) return false;
    uintptr_t records = 0;
    if (!SafeCopy(fe + off::kFrontEnd_SaveRecords, &records, sizeof(records)) || !records) {
        return false;
    }
    for (int i = 0; i < off::kSaveRecord_MaxScan; ++i) {
        const uintptr_t rec = records + static_cast<size_t>(i) * off::kSaveRecord_Stride;
        char name[80] = {};
        if (!SafeCopy(rec + off::kSaveRecord_Name, name, sizeof(name) - 1)) return false;
        name[sizeof(name) - 1] = 0;
        if (strncmp(name, "profile_", 8) == 0 || strncmp(name, "steam_profile_", 14) == 0) {
            return true;
        }
    }
    return false;
}

// HAS THE GAME FINISHED LISTING ITS WORKSHOP MODS? (dd_offsets.h has the story.)
//
// A campaign loaded before the game's Workshop list is ready loads WITHOUT its
// mods: no error, modded skins reset, modded rules (walking speed, classes,
// monsters) missing -- on that player only. Hand test 2026-10-10: three games
// restarted at once to join, loaded 14 s later, and none had a single mod; one
// game alone was ready in time. Not a matter of how long to wait: the engine
// says when it is ready, and the join asks.
bool WorkshopListReady() {
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (!base) return true;
    unsigned char steam = 0;
    if (!SafeCopy(base + off::kGlobal_SteamInitOk, &steam, 1) || !steam) return true;
    uintptr_t services = 0;
    if (!SafeCopy(base + off::kGlobal_UserServices, &services, sizeof(services)) || !services) {
        return false;                       // Steam is up; its services object is on its way
    }
    unsigned char ready = 0;
    if (!SafeCopy(services + off::kUserServices_UgcReady, &ready, 1)) return true;
    return ready != 0;
}

// How many Workshop mods the game has listed as installed, and how many it is
// still asking Steam about (-1 = not readable). For the log: a campaign that
// loads without its mods is otherwise invisible from here.
void WorkshopCounts(int* installed, int* pending) {
    *installed = -1;
    *pending = -1;
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    uintptr_t services = 0;
    if (!base || !SafeCopy(base + off::kGlobal_UserServices, &services, sizeof(services)) ||
        !services) {
        return;
    }
    uintptr_t v[2] = {};
    if (SafeCopy(services + kServices_InstalledMods, v, sizeof(v)) && v[1] >= v[0]) {
        *installed = static_cast<int>((v[1] - v[0]) / 8);
    }
    if (SafeCopy(services + kServices_PendingMods, v, sizeof(v)) && v[1] >= v[0]) {
        *pending = static_cast<int>((v[1] - v[0]) / 8);
    }
}

uintptr_t StateGlobalAddr() {
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    return base ? base + off::kGlobal_GameState : 0;
}

// What does a save directory look like once the engine HAS set one?
//
// At front-end time the field is empty, so there is nothing to copy the shape
// from -- and writing a std::string as if it were a char buffer (or the reverse)
// corrupts it. So dump the neighbourhood once the game is actually in a
// campaign: whatever is there then is a correctly formed value, and its layout
// says how to build one.
void DumpSaveDirOnce() {
    static bool done = false;
    if (done) return;
    const uintptr_t darkest = DarkestInstance();
    if (!darkest) return;
    done = true;

    const uintptr_t start = darkest + off::kDarkest_SaveDirectory - 0x20;
    for (int row = 0; row < 6; ++row) {
        const uintptr_t at = start + row * 16;
        unsigned char b[16] = {};
        if (IsBadReadPtr(reinterpret_cast<void*>(at), sizeof(b))) return;
        __try {
            memcpy(b, reinterpret_cast<const void*>(at), sizeof(b));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return;
        }
        char hex[64] = {};
        char asc[24] = {};
        for (int i = 0; i < 16; ++i) {
            sprintf_s(hex + i * 3, 4, "%02X ", b[i]);
            asc[i] = (b[i] >= 0x20 && b[i] <= 0x7E) ? static_cast<char>(b[i]) : '.';
        }
        LogV("   Darkest+0x%03llX  %s |%s|",
             static_cast<unsigned long long>(off::kDarkest_SaveDirectory - 0x20 + row * 16),
             hex, asc);
    }
}

// Say why a load is not finishing, instead of leaving it looking hung.
//
// After the join the guest sat in as_loading_screen_wait for minutes, ticking
// normally. That state's own body does nothing but set a flag -- the move out of
// it happens in UpdateLogicInternal, gated on the load-complete flag and a
// predicate on the Darkest object. Reporting the three transition variables
// turns "it hangs" into "this half of the gate is unsatisfied", which is the
// difference between a mystery and a next step.
void ReportStallOnce(int now) {
    static DWORD last_report = 0;
    static DWORD since = 0;
    static int last = -1;
    if (now != last) { last = now; since = GetTickCount(); last_report = 0; return; }
    if (!since) return;
    // Only worth saying for a state that is supposed to be transient.
    if (now != 25 && now != 2 && now != 6) return;
    const DWORD held = GetTickCount() - since;
    if (held < 15000) return;
    // REPEATEDLY, not once. A single line said "stuck at 15s" and nothing after,
    // so a load that never finished looked the same as one that took 16 seconds.
    // The three values below are what the engine is waiting on, and watching them
    // move (or not) is the difference between slow and stuck.
    if (last_report && GetTickCount() - last_report < 30000) return;
    last_report = GetTickCount();

    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    int phase = -1, pending = -1;
    unsigned char loaded = 0xFF;
    SafeCopy(base + off::kGlobal_StatePhase, &phase, sizeof(phase));
    SafeCopy(base + off::kGlobal_PendingState, &pending, sizeof(pending));
    SafeCopy(base + off::kGlobal_LoadComplete, &loaded, sizeof(loaded));
    Logf("join: still in state %d (%s) after %lus -- transition phase=%d, pending "
         "state=%d (%s), load-complete flag=%u. The move out of here needs phase "
         "2 AND the load flag at 1; whichever of those is not so is what it is "
         "waiting on",
         now, GameStateName(now), held / 1000, phase, pending,
         (pending >= 0 && pending < 28) ? GameStateName(pending) : "?", loaded);
}

// THE JOIN ALSO PRESSES CONTINUE.
//
// "Press [SPACE] or [CLICK] to Continue" waits for ever. The join drives the guest
// through every other screen, and this one is part of getting into the host's
// game -- but it was left to the player, and a guest who looked away sat there
// while the host's sync hold ran out and the host played on. The guest then
// arrived at the opening turn of a fight the host had already moved past, each
// side waiting on the other for good. So once the load has finished (the flag the
// engine itself waits on), the joining guest presses space for the player,
// through the same input road a real key takes.
void AutoContinueLoadingScreen(int now) {
    static DWORD since = 0;
    static DWORD last_press = 0;
    if (CurrentRole() != Role::Guest || now != 25) { since = 0; return; }
    const DWORD t = GetTickCount();
    if (!since) { since = t; return; }
    if (t - since < 1500 || t - last_press < 3000) return;
    unsigned char loaded = 0;
    SafeCopy(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + off::kGlobal_LoadComplete,
             &loaded, sizeof(loaded));
    if (loaded != 1) return;
    if (RemoteInjectKey("space")) {
        last_press = t;
        Logf("join: the loading screen is done -- pressing continue for the joining guest");
    }
}

void ReportVerdict(int now) {
    AutoContinueLoadingScreen(now);
    if (InCampaign(now)) DumpSaveDirOnce();
    ReportStallOnce(now);
    if (g_verdict) return;

    // NEVER CALL A LOAD IN PROGRESS A FAILURE.
    //
    // The first version gave up after a flat 20 seconds and printed FAILED while
    // the guest was sitting in state 2 with the loader thread still streaming
    // assets and its heap still climbing past 1.1GB. It had in fact done exactly
    // what it was asked to. A wrong verdict is worse than a late one -- it was
    // reported as a dead end when the mechanism worked.
    //
    // So states 1 and 2 are "still working" and are never judged, however long
    // they take; only being stuck back in the front end is a failure.
    const DWORD waited = GetTickCount() - g_fired_at;
    if (now == 1 || now == 2) return;
    if (!InCampaign(now) && waited < 60000) return;

    g_verdict = true;
    if (InCampaign(now)) {
        // "IN A CAMPAIGN" IS NOT SUCCESS. It said SUCCEEDED twice while the
        // guest was in a campaign nobody asked for -- once in the player's own
        // old save, once in a brand new game at steam_profile_0. Reaching a
        // campaign is easy; reaching the RIGHT one is the entire problem, so the
        // verdict asks the only question that matters.
        // Either naming scheme counts: the engine uses "profile_N" with local
        // saves and "steam_profile_N" with Steam storage, and a verdict that
        // knows only one calls a perfectly correct load WRONG.
        char have[132] = {};
        const bool read = ReadProfileName(have, sizeof(have));
        if (read && NameMatches(have, g_profile)) {
            Logf("JOIN: SUCCEEDED -- guest is in \"%s\", state %d (%s), %lums "
                 "after entering as_process_profile. The RIGHT campaign, with no "
                 "human input", have, now, GameStateName(now), waited);
        } else {
            Logf("JOIN: WRONG CAMPAIGN -- guest reached state %d (%s) but loaded "
                 "\"%s\", which is not profile_%d. The slot index chooses the "
                 "campaign; if this happens the index was changed between being "
                 "set and being read",
                 now, GameStateName(now), read && have[0] ? have : "<unknown>",
                 g_profile);
        }
    } else {
        Logf("JOIN: FAILED -- %lums after asking for state %d the guest is in "
             "state %d (%s), not a campaign. The state global alone does not "
             "carry the game into a load; whatever the front end does on its "
             "way out has to be done as well",
             waited, g_join_state, now, GameStateName(now));
    }
}

} // namespace

bool g_leave_pending = false;

void LogWorkshopState(const char* when) {
    int installed = 0, pending = 0;
    WorkshopCounts(&installed, &pending);
    Logf("workshop: %s -- the game lists %d mod(s) as installed, %d still being asked "
         "about, list %s", when, installed, pending, WorkshopListReady() ? "READY" : "not ready");
}

void LeaveToMainMenu() {
    if (CurrentRole() != Role::Guest) return;
    g_mode = 0;                 // stop following, or the join pulls us back in
    if (g_leave_pending) return;
    g_leave_pending = true;
    Logf("leave: returning to the main menu on request -- following is off until "
         "Join is pressed again");
}

void JoinSetMode(int mode) {
    if (g_mode == mode) return;
    g_mode = mode;
    Logf("join %s -- chosen in the panel%s", mode ? "ON" : "OFF",
         mode && g_profile < 0 ? "; the co-op slot is chosen when the host's save arrives"
                               : "");
}

static int g_mode_before_failure = 0;

void JoinCannotLoad() {
    if (!g_mode) return;
    g_mode_before_failure = g_mode;
    g_mode = 0;
    Logf("join: this game cannot load the host's campaign -- it says so to the host, which "
         "plays on instead of waiting for it");
}

void JoinCanLoad() {
    if (!g_mode_before_failure) return;
    if (!g_mode) {
        g_mode = g_mode_before_failure;
        Logf("join: the host's campaign can be loaded now -- following again");
    }
    g_mode_before_failure = 0;
}

bool JoinFollowing() { return g_mode != 0; }

void JoinSetProfile(int profile) {
    if (g_profile == profile) return;
    Logf("join: the host's campaign is in co-op slot profile_%d (was %d)", profile,
         g_profile);
    g_profile = profile;
}

int CurrentCampaignSlot() {
    if (!InCampaign(CurrentGameState())) return -1;
    char name[132] = {};
    if (!ReadProfileName(name, sizeof(name))) return -1;
    const char* p = strncmp(name, "steam_profile_", 14) == 0 ? name + 14
                  : strncmp(name, "profile_", 8) == 0        ? name + 8
                                                              : nullptr;
    if (!p || *p < '0' || *p > '9') return -1;
    return atoi(p);
}

void JoinHostAutoload(int host_profile) {
    if (host_profile < 0) return;
    g_host_autoload = true;
    g_mode = 2;                // load at the menu without waiting for a peer
    g_profile = host_profile;
    Logf("join: DEVELOPER TEST -- the host will load profile_%d by itself", host_profile);
}

void InstallJoin(int mode, int join_state, int profile) {
    g_mode = mode;
    if (join_state > 0) g_join_state = join_state;
    g_profile = profile;
    if (!mode) return;
    if (g_profile < 0) {
        // Not a reason to switch off: the slot is chosen when the host's save
        // arrives, and until then PollJoin loads nothing.
        Logf("join ON  -- waiting for the host's save to choose a co-op slot");
        return;
    }
    Logf("join ON  mode=%d state=%d (%s) profile_%d -- %s", mode,
         g_join_state, GameStateName(g_join_state), g_profile,
         mode >= 2 ? "SELF-TEST: will enter as_process_profile on its own, no "
                     "host required"
                   : "will enter as_process_profile once the peer is in a campaign");
}

void RequestRejoin(const char* why) {
    if (CurrentRole() != Role::Guest) return;
    // Do not claim to be rejoining when joining is off. The log said "back at
    // the front end, joining again" on a guest whose join was disabled, which
    // read like success and was not.
    if (!g_mode) {
        static bool said = false;
        if (!said) {
            said = true;
            Logf("rejoin ignored (%s) -- the join is disabled on this side, so "
                 "there is nothing to rejoin with",
                 why ? why : "no reason given");
        }
        return;
    }
    if (g_rejoin_pending) return;
    g_rejoin_pending = true;
    g_leaving = false;
    Logf("rejoin requested: %s", why ? why : "no reason given");
}

bool RejoinPending() { return g_rejoin_pending; }

// NOT WHILE THE ENGINE IS ANIMATING (2026-10-23, guest crash in the Hamlet): an
// unload asked during the town->embark transition freed the screen while its
// tween was still running; the engine's tween update (0x35C9B0) then wrote into
// the freed screen (Darkest.exe+0x35CB85). The engine's running tweens are a
// count it keeps itself (hamlet_mirror.h EngineTweensRunning; 0 on an idle
// screen), so the unload waits for 0 -- ordered by the engine, not timed.
//
// THE HAMLET ONLY. In a fight the engine always has tweens running (idle
// animations), so a guest sent the host's fight waited here for ever -- both
// guests of the 2026-10-23 hand test, until F10. Unloads from the dungeon and from
// fights had never needed the wait.
bool EngineStillAnimating(const char* who) {
    // THE ENGINE IS STILL WRITING A SAVE: its storage thread holds a
    // pointer into data the unload frees -- both guests crashed there. Nor before
    // the host's campaign, held for the same reason, is in place.
    if (EngineSaveInFlight() || SaveTransferHeld()) {
        static int said = 0;
        const int now = EngineSaveInFlight() ? 1 : 2;
        if (said != now) {
            said = now;
            Logf("%s: waiting until this game has finished writing %s before leaving the "
                 "campaign", who, now == 1 ? "its save" : "the host's campaign");
        }
        return true;
    }
    // A HERO HELD ON THE MOUSE: unloading under a drag object crashed
    // both guests on a Stage Coach recruit (drag_watch.h). The town and the raid
    // both have drags; the guest's ends when the host's release is replayed.
    const int state = CurrentGameState();
    if ((state == 19 || state == 8) && DragHeld()) {
        static DWORD said_drag = 0;
        if (said_drag != static_cast<DWORD>(state) + 1) {
            said_drag = static_cast<DWORD>(state) + 1;
            Logf("%s: waiting until nothing is held on the mouse before leaving the campaign", who);
        }
        return true;
    }
    if (state != 19) return false;
    const int n = EngineTweensRunning();
    if (n <= 0) return false;
    static DWORD said_for = 0;
    if (said_for != static_cast<DWORD>(CurrentGameState()) + 1) {
        said_for = static_cast<DWORD>(CurrentGameState()) + 1;
        Logf("%s: waiting for the screen's animation to finish before leaving the campaign", who);
    }
    return true;
}

void PollJoin() {
    DragWatchFrame();
    const int state_now = CurrentGameState();

    // Leaving on request. Only from a settled state, for the same reason a
    // re-sync waits: asking for the unload in the middle of an asynchronous
    // raid build killed the guest.
    if (g_leave_pending) {
        if (!InCampaign(state_now)) {
            g_leave_pending = false;          // already out
        } else if ((state_now == 8 || state_now == 19) && !EngineStillAnimating("leave")) {
            const uintptr_t addr = StateGlobalAddr();
            g_leave_pending = false;
            if (addr && !IsBadWritePtr(reinterpret_cast<void*>(addr), sizeof(int))) {
                Logf("leave: asking for state 3 (as_unload_campaign)");
                __try {
                    *reinterpret_cast<volatile int*>(addr) = 3;
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    Logf("leave: writing as_unload_campaign raised an exception");
                }
            }
        }
        return;
    }

    // A re-join in progress outranks everything else.
    //
    // Leaving the campaign is done by the engine's own ToMainMenu, which flushes
    // the save first. Once it lands back at the front end the ordinary join path
    // below takes over, so re-adopting a campaign is exactly the same code as
    // adopting one -- not a second, subtly different implementation.
    if (g_rejoin_pending && CurrentRole() == Role::Guest) {
        // NO CLOCK DECIDES A REJOIN. It gave up after 60 s and left
        // the guest in the old campaign, out of step -- and over the internet, a
        // modded game's load plus the Workshop wait (~20 s, join.cpp) can take
        // longer than that. A load in progress is progress; the one way this
        // can stall is the engine not taking the unload asked for below, and
        // that shows as a settled state again after it was asked.
        if (g_leaving && (state_now == 8 || state_now == 19)) {
            static int asked_again = 0;
            if (asked_again++ < 3) {
                Logf("rejoin: the game is still in state %d (%s) after the unload was "
                     "asked for -- asking again", state_now, GameStateName(state_now));
            }
            g_leaving = false;
        }
        if (InCampaign(state_now)) {
            // ONLY FROM A SETTLED STATE. A re-sync that lands while this side is
            // still loading -- as_raid_start (6), the loading screen (25),
            // raid_start_done (7) -- used to write the unload anyway, into the
            // middle of the engine's asynchronous raid build, and the guest died
            // there. Finishing the load and THEN leaving costs a few seconds and
            // cannot crash.
            if (!g_leaving && state_now != 8 && state_now != 19) {
                // ON THE LOADING SCREEN, PRESS CONTINUE HERE TOO: this
                // branch returns before the join's own press (ReportVerdict), so a
                // guest asked to reload while it was still loading sat on "Press
                // [SPACE] to Continue" -- 37 s and 52 s in the test runs, until
                // someone clicked -- before it could even begin the reload.
                AutoContinueLoadingScreen(state_now);
                static int noted = -1;
                if (noted != state_now) {
                    noted = state_now;
                    Logf("rejoin: waiting for this side to finish loading (state %d, "
                         "%s) before leaving the campaign", state_now,
                         GameStateName(state_now));
                }
                return;
            }
            if (!g_leaving) {
                if (EngineStillAnimating("rejoin")) return;
                g_leaving = true;
                // ASK FOR THE UNLOAD; DO NOT PERFORM IT.
                //
                // The first version CALLED Darkest::ToMainMenu from here and the
                // guest died 125ms later reading address 0x88, with
                // UpdateLogicInternal itself (rva 0x3E2164) on the return chain.
                // This poll runs at the START of that function, so ToMainMenu
                // tore the campaign down and the rest of the same frame then
                // walked the structures it had just freed.
                //
                // as_unload_campaign is a state the engine enters on its own
                // (UpdateLogicInternal sets it directly), and UpdateStateInternal
                // runs its teardown at a point of the engine's choosing rather
                // than in the middle of somebody else's frame. Same lesson as the
                // join: write the value the engine would write, and let it act.
                const uintptr_t addr = StateGlobalAddr();
                if (!addr || IsBadWritePtr(reinterpret_cast<void*>(addr), sizeof(int))) {
                    Logf("rejoin: cannot write the state global -- staying put");
                    g_rejoin_pending = false;
                    g_leaving = false;
                    return;
                }
                Logf("rejoin: asking for state 3 (as_unload_campaign) so the "
                     "engine tears the campaign down at its own safe point");
                __try {
                    *reinterpret_cast<volatile int*>(addr) = 3;
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                    Logf("rejoin: writing as_unload_campaign raised an exception");
                    g_rejoin_pending = false;
                    g_leaving = false;
                }
            }
            return;
        }
        if (AtIdleFrontEnd(state_now) || state_now == 21 || state_now == 22) {
            // Back at the front end: re-arm and let the normal path run.
            g_rejoin_pending = false;
            g_leaving = false;
            g_fired = false;
            g_verdict = false;
            g_ready_seen = false;
            Logf("rejoin: back at the front end, joining again");
        }
        return;
    }

    // RE-ARM AT THE FRONT END.
    //
    // The join is a one-shot per attempt, which is right -- it must not keep
    // firing while a campaign is loading. But "one-shot" leaked into meaning
    // "once per process": a guest that had said "already in a campaign, nothing
    // to do" stayed disarmed forever, so when the player later quit to the menu
    // it sat at the front end and never joined again.
    //
    // Being at the front end with no campaign loaded is, by definition, a
    // position from which joining is the right thing to do. So that condition
    // re-arms it, and every route back to the menu -- a resync, a manual quit,
    // the engine's own -- is covered without each needing to remember to reset a
    // flag.
    if (g_fired && g_mode && CurrentRole() == Role::Guest &&
        !g_rejoin_pending && AtIdleFrontEnd(state_now)) {
        g_fired = false;
        g_verdict = false;
        g_ready_seen = false;
        Logf("join: back at the front end with no campaign -- re-armed");
    }

    if (!g_mode || g_fired) {
        if (g_fired) ReportVerdict(state_now);
        return;
    }
    if (CurrentRole() != Role::Guest && !g_host_autoload) return;

    const int now = state_now;
    if (now < 0) return;

    // Already in a campaign -- somebody loaded one by hand. Nothing to do, and
    // saying so beats silently doing nothing.
    if (InCampaign(now)) {
        g_fired = true;
        g_verdict = true;
        Logf("join: guest is already in state %d (%s) -- a campaign is loaded, "
             "so the join has nothing to do", now, GameStateName(now));
        return;
    }

    if (!AtIdleFrontEnd(now)) return;

    // The menu has to have read its save slots, or the campaign we want is
    // invisible and the join refuses permanently.
    if (!SaveRecordsReady()) {
        static DWORD said = 0;
        if (!said || GetTickCount() - said > 10000) {
            said = GetTickCount();
            Logf("join: waiting for the front end to finish reading its save slots");
        }
        g_ready_seen = false;
        return;
    }

    // ...and its Workshop list, or the campaign loads without its mods.
    {
        static DWORD said = 0;
        static bool waited = false;
        // DEVELOPER TEST ONLY ([diag] test_load_before_workshop=1): do NOT wait,
        // to show what a load before the list is
        // ready does (it loads without mods).
        static int early = -1;
        if (early < 0) {
            char ini[MAX_PATH] = {};
            GetModuleFileNameA(nullptr, ini, sizeof(ini));
            char* slash = strrchr(ini, 92);
            if (slash) slash[1] = 0;
            strcat_s(ini, "ddcoop.ini");
            early = static_cast<int>(DdcIniInt("diag", "test_load_before_workshop", 0, ini));
            if (early) {
                Logf("join: DEVELOPER TEST -- loading without waiting for the Workshop list");
            }
        }
        if (!early && !WorkshopListReady()) {
            if (!said || GetTickCount() - said > 10000) {
                said = GetTickCount();
                Logf("join: waiting for the game to finish listing its Workshop mods -- a "
                     "campaign loaded before that loads without them");
            }
            if (!waited) {
                SetGuestSlotStatus("Waiting for the game to finish listing your Workshop mods "
                                   "-- the host's campaign loads as soon as it has.");
            }
            waited = true;
            g_ready_seen = false;
            return;
        }
        if (waited) {
            waited = false;
            SetGuestSlotStatus("");
            Logf("join: the game's Workshop list is ready");
        }
        static bool counted = false;
        if (!counted) {
            counted = true;
            int installed = 0, pending = 0;
            WorkshopCounts(&installed, &pending);
            Logf("join: the game lists %d Workshop/local mod(s) as installed (%d still being "
                 "asked about)", installed, pending);
        }
    }

    // Mode 1 waits for the host to be somewhere worth joining. Mode 2 does not,
    // so the mechanism can be measured without a second person.
    if (g_mode < 2) {
        GameStateMsg peer{};
        if (!PeerGameState(&peer) || !InCampaign(peer.state)) return;
    }

    // No slot yet: the host's save has not arrived, so there is nothing of
    // ours to load. Loading anything else is how saves get lost.
    if (g_profile < 0) return;

    // THE FRONT END IS DONE, by its own state: it rests at the menu, has read its save slots
    // and has listed its Workshop mods (all above). One whole frame of the game with all of it
    // true, so that nothing is taken out from under the frame that finished it.
    if (!g_ready_seen) {
        g_ready_seen = true;
        return;
    }

    const uintptr_t addr = StateGlobalAddr();
    if (!addr || IsBadWritePtr(reinterpret_cast<void*>(addr), sizeof(int))) {
        g_fired = true;
        g_verdict = true;
        Logf("join: the state global at %p is not writable -- not joining",
             reinterpret_cast<void*>(addr));
        return;
    }

    // WHICH CAMPAIGN IS THIS ABOUT TO LOAD? REFUSE IF IT IS NOT OURS.
    //
    // This gate exists because the version without it did real harm's worth of
    // rehearsal: it loaded one of the player's OWN older campaigns -- a mid-raid
    // save, on an install whose mods are not all present. Loading a modded save
    // without its mods is how saves get destroyed, and it was luck, not design,
    // that nothing was written before the process was killed.
    //
    // The engine names the campaign it is about to load in a plain char[128] at
    // Darkest+1 (Darkest::LoadGameAndPickState reads it there, and compares it
    // against "default_profile"). So there IS a name to check, and the join now
    // refuses unless it matches the profile this guest was launched onto.
    //
    // FAIL CLOSED. Unreadable name, empty name, wrong name, no singleton -- all
    // decline. Never loading is a wasted run; loading the wrong campaign can
    // cost someone their save.
    // THE NAME THE LOADER ACTUALLY WANTS.
    //
    // Measured, not guessed. At the front end this field holds "5" -- the raw
    // -profile argument. Once a campaign is loaded it holds "steam_profile_5".
    // Those are different strings, and the loader compares this field against
    // "default_profile", so what it wants is the second form. The join that
    // "worked" but started a new game was firing with "5" in the field: no
    // campaign of that name, so a new one.
    char want[64] = {};
    sprintf_s(want, sizeof(want), "steam_profile_%d", g_profile);

    char have[132] = {};
    if (!ReadProfileName(have, sizeof(have))) {
        g_fired = true;
        g_verdict = true;
        Logf("JOIN: REFUSING -- cannot read the campaign name at Darkest+1, so "
             "there is no way to tell which save this would load");
        return;
    }
    // PICK THE SLOT, which is what actually chooses a campaign.
    //
    // The previous version wrote the NAME into Darkest+1 and watched the engine
    // overwrite it a moment later. That field is the destination of a copy made
    // in UpdateStateInternal's case 0x18 -- the very state this join enters --
    // and the copy's SOURCE is an array of save records indexed by an int:
    //
    //     name = records[ *(int*)(frontEnd + 0x1DD4) ]   // stride 0xC10
    //
    // With that index left at 0 the join loaded steam_profile_0 and, when no
    // such campaign existed, started a new game. So the index is the lever, and
    // setting it means the ENGINE names the campaign -- the mod never has to.
    //
    // The slot is located by matching the name in the record, never by assuming
    // an order: profiles get deleted and the list shifts. If no slot carries
    // this guest's campaign, the join declines. That is the whole safety story
    // here -- a campaign that is not ours is not reachable, rather than merely
    // checked for afterwards.
    (void)have;
    if (CurrentRole() == Role::Guest) ReadSaveSlotsAgain();
    const int slot = FindSlotForCampaign(g_profile);
    if (slot < 0 && CurrentRole() == Role::Guest && CoopSlotHasCampaign(g_profile)) {
        // The campaign is on disk but the menu listed its slots before it
        // arrived. Restart once; the next run sees it. RestartGame refuses a
        // second restart for the same slot, which falls through to REFUSING.
        char why[96] = {};
        sprintf_s(why, sizeof(why), "the host's campaign is in co-op slot profile_%d",
                  g_profile);
        if (!RestartGame(why, g_profile)) {
            // Never leave the player at the menu wondering why nothing happens.
            SetGuestSlotStatus("The host's campaign has arrived, but the game must be "
                               "restarted once to show it. Close the game and start it "
                               "again to finish joining.");
        }
    }
    if (slot < 0) {
        g_fired = true;
        g_verdict = true;
        Logf("JOIN: REFUSING -- no OCCUPIED save slot holds \"%s\". A slot named "
             "that may still exist and be empty: the name is written when a slot "
             "is cleared, so only the +0x145 flag distinguishes a campaign from "
             "an empty envelope. Loading an empty one starts a new game, which is "
             "exactly what happened before this check existed",
             want);
        return;
    }

    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    uintptr_t fe = 0;
    SafeCopy(base + off::kGlobal_FrontEnd, &fe, sizeof(fe));
    const uintptr_t index_field = fe + off::kFrontEnd_SelectedSlot;
    if (!fe || IsBadWritePtr(reinterpret_cast<void*>(index_field), sizeof(int))) {
        g_fired = true;
        g_verdict = true;
        Logf("JOIN: REFUSING -- slot %d holds \"%s\" but the selection index is "
             "not writable", slot, want);
        return;
    }
    int before = -1;
    SafeCopy(index_field, &before, sizeof(before));
    __try {
        *reinterpret_cast<volatile int*>(index_field) = slot;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_fired = true;
        g_verdict = true;
        Logf("JOIN: REFUSING -- writing the slot index raised an exception");
        return;
    }
    Logf("join: selected slot %d (\"%s\"); the index was %d, which is why earlier "
         "attempts loaded the wrong campaign", slot, want, before);

    // WHICH CAMPAIGN IS THIS ABOUT TO LOAD?
    //
    // The first successful join walked 23 -> 1 -> 2 exactly as asked and then
    // started a NEW game rather than the profile it was launched onto -- a mod's
    // starting_save, which is not what -profile 5 names. So the interesting
    // value is what the game thinks its save directory is at the moment of the
    // write. If it reads "profile_5" the directory is right and the missing
    // piece is the front end's continue-vs-new choice; if it reads anything
    // else, -profile never reached this field and that is the whole bug.
    const uintptr_t darkest = DarkestInstance();
    if (darkest) {
        char dir[64] = {};
        const uintptr_t field = darkest + off::kDarkest_SaveDirectory;
        if (!IsBadReadPtr(reinterpret_cast<void*>(field), sizeof(dir) - 1)) {
            __try {
                memcpy(dir, reinterpret_cast<const void*>(field), sizeof(dir) - 1);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                dir[0] = 0;
            }
        }
        for (size_t i = 0; i < sizeof(dir); ++i) {
            if (dir[i] && (dir[i] < 0x20 || dir[i] > 0x7E)) dir[i] = '.';
        }
        Logf("join: Darkest=%p  save directory field [+0x%llX] = \"%s\"",
             reinterpret_cast<void*>(darkest),
             static_cast<unsigned long long>(off::kDarkest_SaveDirectory), dir);
    } else {
        Logf("join: the Darkest singleton is not known yet -- cannot say which "
             "campaign this will load");
    }

    g_fired = true;
    g_state_at_fire = now;
    g_fired_at = GetTickCount();
    Logf("JOIN: asking for state %d (%s) from state %d (%s). Writing 1 directly "
         "hung the game, so this takes the engine's own route out of the front "
         "end and lets it reach as_process_profile by itself",
         g_join_state, GameStateName(g_join_state), now, GameStateName(now));

    __try {
        *reinterpret_cast<volatile int*>(addr) = g_join_state;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_verdict = true;
        Logf("JOIN: FAILED -- writing the state global raised an exception");
    }
}

} // namespace ddc
