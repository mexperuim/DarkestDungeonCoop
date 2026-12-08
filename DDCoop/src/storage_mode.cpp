// storage_mode.cpp -- keep saves in local files instead of Steam storage.

#include "storage_mode.h"
#include "ini_gate.h"

#include <windows.h>
#include <cstring>

#include "dd_offsets.h"
#include "log.h"

namespace ddc {
namespace {

bool g_want_local = false;
bool g_reported = false;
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

} // namespace

void InstallStorageMode(int local_saves) {
    g_want_local = local_saves != 0;
    if (!g_want_local) return;
    if (TestHold()) return;

    unsigned char before = 0xFF;
    ReadFlag(&before);
    const bool ok = WriteFlag(0);
    unsigned char after = 0xFF;
    ReadFlag(&after);
    Logf("storage mode: LOCAL FILES requested -- flag [0x%llX] was %u, now %u%s. "
         "Saves become Documents\\Darkest\\profile_N, which the mod can copy; "
         "campaigns still in Steam storage need their files copied across once",
         static_cast<unsigned long long>(off::kGlobal_UseSteamStorage), before, after,
         ok ? "" : " (WRITE FAILED)");
}

void PollStorageMode() {
    if (!g_want_local) return;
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
