#include "autolaunch.h"
#include "ini_gate.h"

#include <windows.h>
#include <cstdio>
#include <cstring>
#include <string>

#include "log.h"

namespace ddc {
namespace {

bool g_auto_host = false;
int g_host_profile = 0;
int g_width = 1280;
int g_height = 720;
int g_delay_ms = 6000;
char g_exe[MAX_PATH] = {};
char g_game_dir[MAX_PATH] = {};
char g_ini[MAX_PATH] = {};

int Ini(const char* key, int fallback) {
    return static_cast<int>(DdcIniInt("coop", key, fallback, g_ini));
}

// The environment the guest should see: ours, minus every DD_COOP_* setting,
// plus the guest's own. Built as a separate block rather than by changing this
// process's variables and letting the child inherit them -- the role is read
// while the game runs, and the host must never, even for an instant, look like
// a guest to its own code.
//
// No guest slot: the guest picks its own co-op slot when the host's save
// arrives, and restarts once if its menu has not seen that slot yet.
std::string GuestEnvironment() {
    std::string block;
    LPCH env = GetEnvironmentStringsA();
    if (env) {
        for (const char* p = env; *p; p += strlen(p) + 1) {
            if (_strnicmp(p, "DD_COOP_", 8) == 0) continue;
            block.append(p);
            block.push_back('\0');
        }
        FreeEnvironmentStringsA(env);
    }
    char v[64] = {};
    const auto add = [&block](const char* k, const char* val) {
        block.append(k);
        block.push_back('=');
        block.append(val);
        block.push_back('\0');
    };
    add("DD_COOP_ROLE", "guest");
    add("DD_COOP_JOIN_MODE", "1");
    sprintf_s(v, sizeof(v), "%d", g_host_profile);
    add("DD_COOP_HOST_PROFILE", v);
    block.push_back('\0');
    return block;
}

// The host has to be listening before the guest dials in, which is what the
// script's six-second pause was for.
DWORD WINAPI GuestThread(LPVOID) {
    Sleep(g_delay_ms > 0 ? static_cast<DWORD>(g_delay_ms) : 0);

    char cmd[1024] = {};
    sprintf_s(cmd, sizeof(cmd),
              "\"%s\" -size %d %d -skipfeflowintro -skiptutorial -enable_autobattle",
              g_exe, g_width, g_height);
    std::string env = GuestEnvironment();

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessA(g_exe, cmd, nullptr, nullptr, FALSE, 0,
                                   env.data(), g_game_dir, &si, &pi);
    if (ok) {
        Logf("autolaunch: started the guest window (pid %lu)", pi.dwProcessId);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        Logf("autolaunch: could not start the guest window (error %lu) -- "
             "the host keeps running on its own", GetLastError());
    }
    return 0;
}

// Set when this launch's role came from the ini rather than from the
// environment. Such a role is SINGLE USE: ConsumeStickyRole() clears it once
// the game is up, so the next plain Steam launch is an ordinary single-player
// game. A role that outlives the session it was chosen in is how a player who
// joined a friend once ended up commanding monsters in their own campaign.
bool g_role_from_ini = false;

bool FindGameDir() {
    strcpy_s(g_game_dir, g_exe);
    for (int up = 0; up < 3; ++up) {
        char* s = strrchr(g_game_dir, '\\');
        if (!s) return false;
        *s = '\0';
    }
    return true;
}

} // namespace

void BootstrapAutoHost() {
    char role[16] = {};
    if (GetEnvironmentVariableA("DD_COOP_ROLE", role, sizeof(role)) && role[0]) {
        return;   // the guest we started, or a script launch: already decided
    }

    GetModuleFileNameA(nullptr, g_exe, sizeof(g_exe));
    strcpy_s(g_ini, g_exe);
    char* slash = strrchr(g_ini, '\\');
    if (!slash) return;
    slash[1] = '\0';
    strcat_s(g_ini, "ddcoop.ini");

    // [coop] role:  local = this PC hosts and opens the guest window (the same
    //                       as auto_launch=1)
    //               host  = this PC hosts; the guest plays on another PC
    //               guest = this PC joins the host at [net] host_ip
    // Anything else, or nothing, leaves the game single-player.
    char role_s[16] = {};
    DdcIniStr("coop", "role", "", role_s, sizeof(role_s), g_ini);
    const bool as_guest = _stricmp(role_s, "guest") == 0;
    const bool host_only = _stricmp(role_s, "host") == 0;
    const bool local = _stricmp(role_s, "local") == 0 ||
                       (!role_s[0] && Ini("auto_launch", 0) == 1);
    if (as_guest) {
        g_role_from_ini = true;
        char gv[16] = {};
        SetEnvironmentVariableA("DD_COOP_ROLE", "guest");
        SetEnvironmentVariableA("DD_COOP_JOIN_MODE", "1");
        sprintf_s(gv, sizeof(gv), "%d", Ini("host_profile", 0));
        SetEnvironmentVariableA("DD_COOP_HOST_PROFILE", gv);
        return;
    }
    if (!local && !host_only) return;   // single player, untouched

    g_role_from_ini = true;
    g_host_profile = Ini("host_profile", 0);
    g_width = Ini("width", 1280);
    g_height = Ini("height", 720);
    g_delay_ms = Ini("guest_delay_ms", 6000);
    if (!FindGameDir()) return;

    char v[16] = {};
    SetEnvironmentVariableA("DD_COOP_ROLE", "host");
    SetEnvironmentVariableA("DD_COOP_JOIN_MODE", "0");
    sprintf_s(v, sizeof(v), "%d", g_host_profile);
    SetEnvironmentVariableA("DD_COOP_HOST_PROFILE", v);
    // Only the local setup opens a second window; a host whose guest is on
    // another PC just waits for it to connect.
    g_auto_host = local;
}

void ConsumeStickyRole() {
    if (!g_role_from_ini) return;
    // [diag] sticky_role=1 keeps the old behaviour for the test installs, which
    // relaunch both sides repeatedly. Releases have no [diag] section at all.
    if (DdcIniInt("diag", "sticky_role", 0, g_ini) == 1) {
        Logf("role: [coop] role stays set (diag sticky_role=1) -- test setup only");
        return;
    }
    // Deliberately NOT done in BootstrapAutoHost: that runs under the loader
    // lock, where only environment writes are safe. This runs seconds later on
    // the init thread.
    char role[16] = {};
    GetEnvironmentVariableA("DD_COOP_ROLE", role, sizeof(role));
    WritePrivateProfileStringA("coop", "role", "", g_ini);
    Logf("role: this game is the %s for THIS SESSION ONLY -- [coop] role is now "
         "cleared, so launching normally from Steam is a single-player game "
         "again. Press Host or Join in the panel (F9) to play co-op next time",
         role[0] ? role : "co-op side");
}

void StartAutoGuest() {
    if (!g_auto_host) return;
    HANDLE t = CreateThread(nullptr, 0, GuestThread, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
}

bool AutoHostActive() { return g_auto_host; }

bool LaunchLocalGuestWindow() {
    GetModuleFileNameA(nullptr, g_exe, sizeof(g_exe));
    strcpy_s(g_ini, g_exe);
    char* slash = strrchr(g_ini, '\\');
    if (!slash) return false;
    slash[1] = '\0';
    strcat_s(g_ini, "ddcoop.ini");
    if (!FindGameDir()) return false;
    g_host_profile = Ini("host_profile", 0);
    g_width = Ini("width", 1280);
    g_height = Ini("height", 720);
    g_delay_ms = 500;   // already listening: the panel started hosting first
    HANDLE t = CreateThread(nullptr, 0, GuestThread, nullptr, 0, nullptr);
    if (!t) return false;
    CloseHandle(t);
    return true;
}

} // namespace ddc
