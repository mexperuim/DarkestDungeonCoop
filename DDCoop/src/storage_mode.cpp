// storage_mode.cpp -- keep saves in local files instead of Steam storage.

#include "storage_mode.h"
#include "ini_gate.h"

#include <windows.h>
#include <cstring>

#include "crashinfo.h"
#include "dd_offsets.h"
#include "log.h"

namespace ddc {
namespace {

bool g_want_local = false;
bool g_reported = false;
bool g_from_the_start = false;   // the game itself starts on local files (StartOnLocalFiles)
unsigned long g_reasserts = 0;
// DEVELOPER TEST ONLY ([diag] test_storage_hold_ms=N): leave the flag alone until
// N ms after this dll loaded -- to tell what an early clear does to the game's
// own start-up from what the mod's other early hooks do.
DWORD g_test_not_before = 0;

bool TestHold() {
    static int hold = -1;
    static DWORD loaded = GetTickCount();
    if (hold < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, 92);
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        hold = static_cast<int>(DdcIniInt("diag", "test_storage_hold_ms", 0, ini));
        if (hold > 0) Logf("storage mode: DEVELOPER TEST -- the flag is left alone for %d ms", hold);
    }
    return hold > 0 && GetTickCount() - loaded < static_cast<DWORD>(hold);
}

uintptr_t FlagAddr() {
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    return base ? base + off::kGlobal_UseSteamStorage : 0;
}

bool ReadFlag(unsigned char* out) {
    const uintptr_t a = FlagAddr();
    if (!a || IsBadReadPtr(reinterpret_cast<void*>(a), 1)) return false;
    __try {
        *out = *reinterpret_cast<volatile unsigned char*>(a);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool WriteFlag(unsigned char v) {
    const uintptr_t a = FlagAddr();
    if (!a) return false;
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(a), 1, PAGE_READWRITE, &old)) return false;
    bool ok = true;
    __try {
        *reinterpret_cast<volatile unsigned char*>(a) = v;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    VirtualProtect(reinterpret_cast<void*>(a), 1, old, &old);
    return ok;
}

// THE GAME SAYS "STEAM STORAGE" ONCE, WHILE IT STARTS, and lists its save slots soon after. Clearing
// the flag later is a race: a PC that starts slowly listed Steam's slots, and the co-op campaign
// was not among them (2026-12-31, 2.9 s). So that one instruction says 0 instead. Called from
// DllMain, before any of the game's code runs. The poll below stays for anything else.
//
// THE SAME FLAG DECIDES RIGHT AFTER IT WHETHER THERE IS A WORKSHOP: when it is off, the game puts a
// stand-in that knows only the mods folder in the place of Steam's mod list, and every campaign
// loads without its Workshop mods. That line means "did Steam start?", so it is given the game's
// own answer to that. Both changes or neither.
void StartOnLocalFiles() {
    static bool done = false;
    if (done) return;
    done = true;
    unsigned char* base = reinterpret_cast<unsigned char*>(GetModuleHandleW(nullptr));
    unsigned char* set = base + off::kCode_SteamStorageOn;      // mov byte [flag], 1
    unsigned char* ask = base + off::kCode_WorkshopIfStorage;   // cmp byte [flag], 0
    unsigned char* flag = reinterpret_cast<unsigned char*>(FlagAddr());
    if (IsBadReadPtr(set, 7) || IsBadReadPtr(ask, 7)) return;
    int32_t to_set = 0, to_ask = 0;
    memcpy(&to_set, set + 2, sizeof(to_set));
    memcpy(&to_ask, ask + 2, sizeof(to_ask));
    if (set[0] != 0xC6 || set[1] != 0x05 || set[6] != 1 || set + 7 + to_set != flag) return;
    if (ask[0] != 0x80 || ask[1] != 0x3D || ask[6] != 0 || ask + 7 + to_ask != flag) return;
    const int32_t steam = static_cast<int32_t>(base + off::kGlobal_SteamInitOk - (ask + 7));
    DWORD old_ask = 0, old_set = 0;
    if (!VirtualProtect(ask, 7, PAGE_EXECUTE_READWRITE, &old_ask)) return;
    if (VirtualProtect(set, 7, PAGE_EXECUTE_READWRITE, &old_set)) {
        memcpy(ask + 2, &steam, sizeof(steam));
        set[6] = 0;
        VirtualProtect(set, 7, old_set, &old_set);
        g_from_the_start = true;
    }
    VirtualProtect(ask, 7, old_ask, &old_ask);
    FlushInstructionCache(GetCurrentProcess(), set, 7);
    FlushInstructionCache(GetCurrentProcess(), ask, 7);
}

// THE PLAYER'S OWN CAMPAIGNS MUST NEVER BE OPENED. The game keeps ten storage places of its own called
// steam_profile_0..9, each one a folder in Steam Cloud, and a campaign is loaded from and saved to the place its
// slot is NAMED after -- whatever the flag says by then. So a menu that lists steam_profile_N is a menu of the
// player's normal campaigns. StartOnLocalFiles keeps that list from being made; should it ever be made all the
// same, the game says so and closes before anything in it can be opened.
bool SteamSlotName(uintptr_t at) {
    char name[16] = {};
    __try {
        memcpy(name, reinterpret_cast<const void*>(at), sizeof(name) - 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return strncmp(name, "steam_profile_", 14) == 0;
}

bool g_test_message = false;                  // [diag] test_steam_list=3: the message, as in a release
DWORD g_game_thread = 0;                     // the thread this dll was loaded on: the game's own

const UINT kClosedByTheGuard = 77;          // tools\steam_list_test.py looks for this number

const wchar_t kTitle[] = L"Darkest Dungeon Together";

DWORD WINAPI SayIt(LPVOID) {
    MessageBoxW(nullptr, L"The game has listed your normal Darkest Dungeon campaigns instead of your co-op ones.\n\n"
                L"Nothing was opened or changed. The game closes now, so that none of them can be opened by "
                L"mistake. Please start it again.", kTitle, MB_OK | MB_ICONWARNING | MB_TOPMOST);
    // Closed from here and with nothing else first: the game standing still can hold the log, or what Windows
    // needs to end this thread, and then whoever waited for either would wait for good.
    TerminateProcess(GetCurrentProcess(), kClosedByTheGuard);
    return 0;
}

// The game stands still behind the message: no click and no key can open anything. It is stopped wherever it
// happens to be, and there it can hold something Windows needs for the message; then it runs on for a moment
// (far too short to choose a campaign) and is stopped somewhere else, whenever the message is not there or does
// not answer -- also after OK was pressed, until the game is closed.
void TellBehindAStillGame() {
    HANDLE game = nullptr;
    if (g_game_thread && GetCurrentThreadId() != g_game_thread) {
        game = OpenThread(THREAD_SUSPEND_RESUME, FALSE, g_game_thread);
    }
    HANDLE said = CreateThread(nullptr, 0, SayIt, nullptr, CREATE_SUSPENDED, nullptr);
    if (!said) return;                          // no message then; the game closes all the same
    if (game) SuspendThread(game);
    ResumeThread(said);
    while (WaitForSingleObject(said, 250) == WAIT_TIMEOUT) {
        if (!game) continue;
        const HWND box = FindWindowW(L"#32770", kTitle);
        DWORD_PTR answer = 0;
        // Nothing is logged here: the game may hold the log.
        if (box && IsWindowVisible(box) && SendMessageTimeoutW(box, WM_NULL, 0, 0, SMTO_NORMAL, 250, &answer)) continue;
        ResumeThread(game);
        Sleep(3);
        SuspendThread(game);
    }
}

void CloseBeforeSteamSaves(const char* where) {
    static volatile LONG closing = 0;
    if (InterlockedExchange(&closing, 1) != 0) Sleep(INFINITE);      // the other one is closing the game already
    Logf("storage mode: STEAM SAVES GUARD -- %s holds this player's normal campaigns in Steam Cloud, not the "
         "co-op ones. Nothing was opened or changed; the game closes now. Start it again", where);
    CrashInfoCleanExit();
    if (!DdcDevBuild() || g_test_message) {
        TellBehindAStillGame();
    }
    LogClose();
    TerminateProcess(GetCurrentProcess(), kClosedByTheGuard);
}

#ifdef DDCOOP_DEV
// [diag] test_steam_list=1: once the menu has its list, the names in it (in memory only) become Steam's.
void TestSteamList(uintptr_t records) {
    static int want = -1;
    if (want < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        if (char* slash = strrchr(ini, 92)) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        want = static_cast<int>(DdcIniInt("diag", "test_steam_list", 0, ini));
    }
    if (want <= 0) return;
    g_test_message = want == 3;
    __try {
        if (strncmp(reinterpret_cast<const char*>(records), "profile_", 8) != 0) return;
        want = 0;
        memcpy(reinterpret_cast<void*>(records + off::kSaveRecord_Stride), "steam_profile_1", 16);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    Logf("storage mode: DEVELOPER TEST -- a slot in the menu's list now has a Steam name");
}
#endif

void GuardSteamSaves() {
    uintptr_t fe = 0, records = 0;
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    __try {
        fe = *reinterpret_cast<uintptr_t*>(base + off::kGlobal_FrontEnd);
        if (fe) records = *reinterpret_cast<uintptr_t*>(fe + off::kFrontEnd_SaveRecords);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    if (!records) return;
#ifdef DDCOOP_DEV
    TestSteamList(records);
#endif
    for (int i = 0; i < 9; ++i) {
        if (SteamSlotName(records + i * off::kSaveRecord_Stride)) CloseBeforeSteamSaves("the menu's list");
    }
}

// On a thread of its own, from the moment the dll is loaded: the rest of the mod comes up seconds later, and the
// menu can be there first. It needs nothing but the game's memory.
DWORD WINAPI SteamSavesWatch(LPVOID) {
    for (;;) {
        GuardSteamSaves();
        Sleep(20);
    }
}

} // namespace

void StartSteamSavesWatch() {
    if (!g_want_local) return;
    g_game_thread = GetCurrentThreadId();
    HANDLE t = CreateThread(nullptr, 0, SteamSavesWatch, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
}

void RefuseSteamCampaign(const char* name) {
    if (g_want_local && name && strncmp(name, "steam_profile_", 14) == 0) {
        CloseBeforeSteamSaves("the slot that was about to load");
    }
}

void InstallStorageMode(int local_saves) {
    g_want_local = local_saves != 0;
    if (!g_want_local) return;
    if (TestHold()) return;
    StartOnLocalFiles();

    unsigned char before = 0xFF;
    ReadFlag(&before);
    const bool ok = WriteFlag(0);
    unsigned char after = 0xFF;
    ReadFlag(&after);
    Logf("storage mode: LOCAL FILES requested -- flag [0x%llX] was %u, now %u%s. "
         "Saves become Documents\\Darkest\\profile_N, which the mod can copy; "
         "campaigns still in Steam storage need their files copied across once%s",
         static_cast<unsigned long long>(off::kGlobal_UseSteamStorage), before, after,
         ok ? "" : " (WRITE FAILED)",
         g_from_the_start ? "" : ". The game's own start could not be told, so a slow start may still list Steam's saves");
}

void PollStorageMode() {
    if (!g_want_local) return;
    GuardSteamSaves();
    if (TestHold()) return;
    unsigned char cur = 0;
    if (!ReadFlag(&cur)) return;
    if (cur == 0) return;

    // Steam initialisation runs after the mod attaches and sets this back, so
    // one write at startup is not enough. Re-asserting is cheap and the count
    // says whether the engine is fighting for it -- a number that keeps climbing
    // would mean the flag is being written every frame by something else, which
    // is worth knowing rather than silently losing.
    WriteFlag(0);
    ++g_reasserts;
    if (!g_reported || g_reasserts == 100 || g_reasserts == 10000) {
        g_reported = true;
        Logf("storage mode: the engine set the storage flag back to %u; cleared "
             "again (%lu time(s) so far)", cur, g_reasserts);
    }
}

bool StorageModeIsLocal() {
    unsigned char cur = 1;
    if (!ReadFlag(&cur)) return false;
    return cur == 0;
}

} // namespace ddc
