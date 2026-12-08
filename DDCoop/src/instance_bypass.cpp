// instance_bypass.cpp -- let a second Darkest.exe run.
//
// Darkest.exe refuses to start twice: it finds the first instance and prints
//   "%s is already running, this instance will be closed"
// then quits. A separate install directory does not help.
//
// Recovered from the previous attempt (recovered/src/dd_mutex.h), including the
// false trail it burned time on, which is worth keeping:
//
//   The obvious guess is a named mutex, and that guess is WRONG. Patching
//   kernel32!CreateMutexW/A installs fine and is then NEVER CALLED -- the guest
//   still dies. The real gate is a WINDOW lookup: the exe imports FindWindowA
//   and carries the window identifiers "redhook" / "Red Hook Prototype" in the
//   string pool immediately before the "already running" message. It looks for
//   the first instance's window.
//
// So: make FindWindow report "no such window" in the guest, and it proceeds.
//
// Two deliberate choices, both inherited:
//
//   IAT patching rather than MinHook. This must run inside DllMain, before the
//   game's entry point. MinHook allocates trampolines and suspends threads,
//   which is far too much to do under the loader lock. An IAT patch is one
//   VirtualProtect and a pointer write.
//
//   Gated on an environment variable, so only the process the launcher marked
//   as the guest is affected. A normal single-player session is untouched, and
//   the host keeps the real behaviour.

#include "instance_bypass.h"

#include <windows.h>
#include <cstring>
#include "iat.h"

namespace ddc {
namespace {

int g_blocked = 0;
bool g_active = false;

HWND WINAPI HookFindWindowA(LPCSTR, LPCSTR) {
    ++g_blocked;
    return nullptr;
}

HWND WINAPI HookFindWindowW(LPCWSTR, LPCWSTR) {
    ++g_blocked;
    return nullptr;
}


} // namespace

void InstallInstanceBypassIfGuest() {
    char role[64] = {};
    // DD_COOP_SECOND_INSTANCE=1 opens a second window WITHOUT choosing its
    // role -- for testing the Host / Join buttons with both players on one PC.
    // Players never need it: "Play on this PC" starts its window as guest.
    char second[8] = {};
    const bool test_second =
        GetEnvironmentVariableA("DD_COOP_SECOND_INSTANCE", second, sizeof(second)) &&
        second[0] == '1';
    // A copy the mod restarted itself (Import, first join): the window it would
    // find is the old copy that is closing, or the other player's window on the
    // same PC. Without this the restarted HOST found the guest's window and
    // quit 75 ms after starting, so "Restart the game now" just closed the game.
    char restarted[16] = {};
    const bool self_restart =
        GetEnvironmentVariableA("DD_COOP_RESTARTED_FOR", restarted, sizeof(restarted)) > 0;
    if (!test_second && !self_restart) {
        if (!GetEnvironmentVariableA("DD_COOP_ROLE", role, sizeof(role))) return;
        if (_stricmp(role, "guest") != 0) return;
    }

    HMODULE exe = GetModuleHandleA(nullptr);
    const bool a = PatchIat(exe, "USER32.dll", "FindWindowA", &HookFindWindowA) != nullptr;
    const bool w = PatchIat(exe, "USER32.dll", "FindWindowW", &HookFindWindowW) != nullptr;
    g_active = a || w;
}

bool InstanceBypassActive() { return g_active; }
int InstanceBypassBlocked() { return g_blocked; }

} // namespace ddc
