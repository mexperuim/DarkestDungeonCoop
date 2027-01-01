// dllmain.cpp -- DDCoop loader.
//
// Ships as dbghelp.dll in _windows/win64/. Darkest.exe imports exactly one
// function from dbghelp (MiniDumpWriteDump) and Windows resolves non-KnownDLLs
// from the application directory first, so dropping this file next to the exe
// loads the mod with no injector, no launcher patch, and no modified game
// binary. The one import is forwarded to the real System32 dbghelp so crash
// dumps keep working.

#include "brain_cooldowns.h"
#include "wave_sync.h"
#include "save_transfer.h"
#include "ini_gate.h"
#include "tile_fight.h"
#include "trinket_sync.h"
#include "effect_sync.h"
#include "item_sync.h"
#include "prop_ask.h"
#include "autolaunch.h"
#include "hero_say.h"
#include "update_check.h"
#include "game_version.h"
#include "version.h"
#include "seats.h"
#include <windows.h>
#include <cstdio>
#include <cstring>
#include <cstdlib>

#include "assert_skip.h"
#include "battle_probe.h"
#include "crashinfo.h"
#include "input_gate.h"
#include "instance_bypass.h"
#include "coop_slots.h"
#include "log.h"
#include "monster_control.h"
#include "movement.h"
#include "frame_hook.h"
#include "overlay.h"
#include "remote.h"
#include "screenshot.h"
#include "hero_ui_guard.h"
#include "game_state.h"
#include "join.h"
#include "save_isolation.h"
#include "storage_mode.h"
#include "sync_barrier.h"
#include "hover_probe.h"
#include "player_monster.h"
#include "mod_check.h"
#include "net.h"
#include "net_auth.h"
#include "art.h"
#include "camp_probe.h"
#include "guest_ui.h"
#include "monster_tooltip.h"
#include "monster_view.h"
#include "retreat_probe.h"
#include "resolve.h"
#include "rng_probe.h"
#include "initiative_sync.h"
#include "resolve_sync.h"
#include "resync.h"
#include "drag_watch.h"
#include "hamlet_mirror.h"
#include "rtti.h"
#include "window_label.h"
#include "settings_file.h"
#include "steam_link.h"

namespace {

ddc::RttiIndex g_rtti;
ddc::Resolver g_resolver;
HMODULE g_real_dbghelp = nullptr;
// The co-op connection start-up asks for, made once start-up is whole.
bool g_start_net = false;
unsigned short g_start_port = 0;
char g_start_ip[64] = {};

void GameDirFile(char* out, size_t n, const char* leaf) {
    GetModuleFileNameA(nullptr, out, static_cast<DWORD>(n));
    char* slash = strrchr(out, '\\');
    if (slash) *(slash + 1) = 0;
    strncat_s(out, n, leaf, _TRUNCATE);
}

int IniInt(const char* section, const char* key, int fallback) {
    char ini[MAX_PATH];
    GameDirFile(ini, sizeof(ini), "ddcoop.ini");
    return static_cast<int>(DdcIniInt(section, key, fallback, ini));
}

// Guest-only parts: each declines unless this side is the guest, so this runs
// at startup and again when the panel picks the guest role.
void InstallGuestOnlyParts() {
    // Installed on every guest, whatever team the host puts it on: they only
    // act while this player is on Monsters (seats.h IControlMonsters).
    static bool tooltip_done = false, ui_done = false;
    // Decides from the role too (on only for the guest); cheap to re-run.
    ddc::InstallMonsterControl(IniInt("net", "monster_control", 1));
    if (!tooltip_done) {
        tooltip_done = ddc::InstallMonsterTooltip(g_resolver, IniInt("probe", "tooltip_probe", 1),
                                                  IniInt("diag", "fade_hunt", 0),
                                                  IniInt("ui", "monster_panel_x", 170),
                                                  IniInt("ui", "monster_panel_y", 790),
                                                  IniInt("ui", "monster_panel_scale", 150));
    }
    if (!ui_done) {
        ui_done = ddc::InstallGuestUi(g_resolver, IniInt("net", "guest_hide_hero_ui", 1),
                                      IniInt("diag", "hide_panels", 7));
    }
}


// A setting that DIFFERS BETWEEN THE TWO PROCESSES.
//
// join_mode, coop_profile and host_profile are not properties of the install --
// they are properties of the ROLE. Keeping them in ddcoop.ini forced host and
// guest into separate game directories, each with its own copy of the file,
// which is why this mod needed two full installs to run.
//
// The launcher sets them per process instead, so one install serves both and a
// user drops two files into _windows\win64 rather than duplicating the game.
// The ini remains the fallback, so an existing two-install setup keeps working.
int RoleInt(const char* env, const char* section, const char* key, int fallback) {
    char buf[32] = {};
    if (GetEnvironmentVariableA(env, buf, sizeof(buf)) && buf[0]) {
        return atoi(buf);
    }
    return IniInt(section, key, fallback);
}

DWORD WINAPI InitThread(LPVOID) {
#ifdef DDCOOP_DEV
    // [diag] test_steam_list=2: the rest of the mod never comes up.
    if (IniInt("diag", "test_steam_list", 0) == 2) return 0;
#endif
    // Before the first setting is read.
    const long made_ini = ddc::MakeSettingsFile();

    // DEFAULTS ARE THE SHIPPING VALUES. A fresh ini carries only what a
    // player might change, so every other key falls back to what is written
    // here -- and these are the values the tested configuration used.
    const int delay = IniInt("probe", "delay_ms", 0);
    Sleep(delay > 0 ? static_cast<DWORD>(delay) : 0);

    ddc::LogOpen("dbghelp proxy");
    // The log window opens with the game for everyone: players and the developer see the same lines live. [log]
    // window=0 turns it off; [diag] console=1 is the old developer switch.
    ddc::LogSetConsole(IniInt("log", "window", 1) != 0 || IniInt("diag", "console", 0) != 0);
    ddc::LogSetVerbose(IniInt("diag", "verbose", 0) != 0);
    if (made_ini > 0) {
        ddc::Logf("settings: there was no ddcoop.ini -- a new one was made");
    } else if (made_ini < 0) {
        ddc::Logf("settings: there is no ddcoop.ini and none could be made (Windows error %ld) -- "
                  "settings will not be remembered", -made_ini);
    }
    {
        char build[64] = {};
        ddc::GameBuildText(build, sizeof(build));
        ddc::Logf("DD Co-op %s, protocol v%u, game build %s", DDCOOP_VERSION,
                  ddc::kProtocolVersion, build);
        if (!ddc::GameBuildSupported()) {
            ddc::Logf("GAME BUILD NOT SUPPORTED -- every game hook stays off, saves are "
                      "not redirected, and the panel says why. Nothing else runs");
            ddc::InstallOverlay(1);
            ddc::NetSetModReady(false);
            return 0;
        }
    }
    if (DdcDevBuild()) {
        ddc::Logf("DEVELOPER BUILD -- every [diag] / [experiment] / [probe] setting is "
                  "listened to. Not for release (make_release.py refuses it)");
    }
    ddc::ReportSaveRedirect();
    ddc::InstallCrashInfo(IniInt("diag", "test_crash", 0));
    ddc::StartAutoGuest();
    ddc::ConsumeStickyRole();
    ddc::Logf("delay_ms=%d", delay);
    if (ddc::InstanceBypassActive()) {
        ddc::Logf("GUEST instance: single-instance window check bypassed (%d lookup(s) blocked)",
                  ddc::InstanceBypassBlocked());
    }

    if (!g_rtti.Build()) {
        ddc::Logf("FATAL: RTTI index failed to build");
        ddc::NetSetModReady(false);
        return 0;
    }

    // Must come before anything else that needs the game past startup: the
    // storage assert fires before the logic loop begins.
    if (IniInt("experiment", "suppress_asserts", 0)) {
        if (g_resolver.module_base() || g_resolver.Init()) {
            ddc::InstallAssertSkip(g_resolver);
        }
    }

    // Transport before the RNG probe: the guest must already be listening when
    // the host publishes its Battle seed, or it misses the one message that
    // matters most.
    if (IniInt("net", "enabled", 1)) {
        char ip[64] = "127.0.0.1";
        char ini[MAX_PATH];
        GameDirFile(ini, sizeof(ini), "ddcoop.ini");
        DdcIniStr("net", "host_ip", "127.0.0.1", ip, sizeof(ip), ini);
        {
            char pw[64] = {};
            DdcReadPassword(pw, sizeof(pw), ini);
            ddc::AuthSetPassword(pw);
            SecureZeroMemory(pw, sizeof(pw));
        }
        ddc::NetSetTestLag(IniInt("diag", "test_lag_ms", 0), IniInt("diag", "test_jitter_ms", 0));
        // A game started (or restarted) from a Steam invite dials the Steam relay
        // instead, once Steam is up -- never the address in the ini.
        ddc::InstallSteamLink();
        // Not yet: at the end of start-up, once the mod is whole (NetSetModReady).
        if (!ddc::SteamJoinPendingAtStartup()) {
            g_start_net = true;
            g_start_port = static_cast<unsigned short>(IniInt("net", "port", 27351));
            strcpy_s(g_start_ip, ip);
        }
    }

    // RNG first: reseeds happen early, and a missed Battle reseed means the
    // two instances are already diverged before anything else matters.
    if (IniInt("probe", "rng_probe", 1)) {
        if (g_resolver.module_base() || g_resolver.Init()) {
            ddc::InstallRngProbe(g_resolver, IniInt("experiment", "force_battle_seed", 0));
            ddc::InstallInitiativeSync(g_resolver, IniInt("net", "initiative_sync", 1));
            ddc::InstallResolveSync(g_resolver, IniInt("net", "resolve_sync", 1));
        }
    }

    if (IniInt("probe", "battle_probe", 1)) {
        if (g_resolver.module_base() || g_resolver.Init()) {
            ddc::InstallBattleProbe(g_resolver, g_rtti,
                                    IniInt("experiment", "force_monster_skill", -1),
                                    IniInt("experiment", "force_target_index", -1),
                                    IniInt("net", "turn_gate_ms", 120000),
                                    IniInt("net", "hero_substitute", 1) != 0,
                                    IniInt("net", "monster_nonblocking", 0) != 0);
        }
    }

    // The gate needs the battle probe's view of whose turn it is, so it goes in
    // after it. The IAT patch itself is harmless earlier, but until the states
    // are resolved the gate reports NotDeciding and blocks nothing anyway.
    ddc::InstallOverlay(IniInt("ui", "overlay", 1));
    {
        char ini[MAX_PATH];
        GameDirFile(ini, sizeof(ini), "ddcoop.ini");
        ddc::LoadTurnAlertSettings(ini);
        ddc::StartUpdateCheck(ini);
    }
    ddc::InstallScreenshot(IniInt("diag", "screenshot", 0));
    ddc::InstallRemoteInput(IniInt("diag", "remote_input", 0));

    // Off by default: the first change that makes the game treat one kind of
    // object as another.
    if (IniInt("net", "player_monsters", 1)) {
        // The risky change REFUSES to install without its safety net.
        //
        // The guard failed to resolve once and monsters claimed player control
        // anyway, reaching the hero UI unprotected -- the exact access violation
        // the guard exists to prevent. A safety net that is optional is not a
        // safety net.
        // hero_ui_suppress=1 makes the guard actually decline the panel show.
        // Off by default: suppression deadlocked the turn it was protecting.
        if (ddc::InstallHeroUiGuard(
                g_resolver, IniInt("net", "hero_ui_suppress", 0) ? 2 : 1)) {
            ddc::InstallPlayerControlledMonsters(g_rtti, 1);
        } else {
            ddc::Logf("player-monster: NOT enabling -- the hero UI guard could not "
                      "install, and without it a monster turn crashes");
        }
    }

    // Level 1 (logging) on EITHER side; hiding is still guest-only.
    //
    // This was gated on the guest role, which left the host with no file
    // visibility at all -- so when the player reported the HOST losing its mods
    // there was nothing to check it against, while the guest's identical
    // question had been answerable all along. An instrument that only ever looks
    // at one of two machines cannot compare them, and comparing them is how
    // every other question here got settled.
    {
        const int level = IniInt("net", "save_isolation", 0);
        const bool guest = (ddc::CurrentRole() == ddc::Role::Guest);
        // Level 2 HIDES profiles and must never run on the host, whose save is
        // the real campaign.
        const int effective = guest ? level : (level > 1 ? 1 : level);
        if (effective > 0) {
            // The guest's slot is known only once the host's save arrives
            // (save_transfer.cpp sets it then).
            ddc::InstallSaveIsolation(effective, -1);
        }
    }


    ddc::InstallStorageMode(IniInt("net", "local_saves", 1));

    ddc::InstallSaveTransfer(IniInt("net", "save_transfer", 1));
    ddc::InstallMovement(IniInt("net", "movement_sync", 1));
    ddc::InstallTileFight(g_resolver, IniInt("net", "tile_fight", 1));
    ddc::InstallBrainCooldowns(g_resolver);
    ddc::InstallTrinketSync(g_resolver, IniInt("net", "trinket_sync", 1));
    ddc::InstallItemSync(g_resolver, IniInt("net", "item_sync", 1));
    ddc::InstallPropAsk(g_resolver);
    ddc::InstallEffectSync(g_resolver, IniInt("net", "effect_sync", 1));
    ddc::InstallWaveSync(g_resolver, IniInt("net", "wave_sync", 1));

    ddc::InstallSyncBarrier(IniInt("net", "sync_barrier", 1));

    ddc::InstallResync(IniInt("net", "resync", 1),
                       RoleInt("DD_COOP_HOST_PROFILE", "net", "host_profile", -1),
                       RoleInt("DD_COOP_GUEST_PROFILE", "net", "coop_profile", -1));

    {
        // Optional. Left unset the Workshop directory is derived from the
        // executable's own location, which is right on any Steam library. The
        // override exists so the MOD MISMATCH path can be exercised by pointing
        // one side at a directory with nothing in it, rather than by
        // unsubscribing real mods to see what happens.
        char ini[MAX_PATH];
        GameDirFile(ini, sizeof(ini), "ddcoop.ini");
        char ws[260] = {};
        DdcIniStr("net", "workshop_path", "", ws, sizeof(ws), ini);
        if (ws[0]) ddc::OverrideWorkshopRoot(ws);
    }

    ddc::InstallGameStateProbe(IniInt("probe", "game_state", 1));

    // Two mechanics nobody has been able to see: retreat (reported as never
    // becoming available) and camping (never played in co-op). Both read only.
    ddc::InstallRetreatProbe(g_resolver, IniInt("probe", "retreat_probe", 1),
                             IniInt("diag", "retreat_gate_report", 0));
    ddc::InstallCampProbe(g_resolver, IniInt("probe", "camp_probe", 1));
    ddc::InstallHamletMirror(g_resolver.module_base());
    ddc::InstallDragWatch(g_resolver.module_base());
    ddc::InstallMonsterView(IniInt("diag", "struct_dump", 0));
    {
        // The game folder is three levels above the win64 folder, which is
        // where shared/, monsters/ and heroes/ live.
        char root[MAX_PATH];
        GetModuleFileNameA(nullptr, root, sizeof(root));
        for (int up = 0; up < 3; ++up) {
            char* slash = strrchr(root, '\\');
            if (slash) *slash = 0;
        }
        ddc::InstallArt(root);
    }
    ddc::SetOverlaySkillBar(IniInt("ui", "skillbar_x", 470),
                            IniInt("ui", "skillbar_y", 40));
    {
        // The host's last team layout (seats.h).
        char ini[MAX_PATH] = {}, teams[16] = {}, monsters[16] = {};
        GameDirFile(ini, sizeof(ini), "ddcoop.ini");
        DdcIniStr("coop", "teams", "", teams, sizeof(teams), ini);
        DdcIniStr("coop", "monsters", "", monsters, sizeof(monsters), ini);
        ddc::LoadSeatSettings(teams, monsters);
    }
    InstallGuestOnlyParts();
    // THE ROLE IS OFTEN CHOSEN AFTER STARTUP. With the release ini the player
    // presses Join in the panel once the game is up, and the guest-only parts
    // above -- the monster command panel's driver, the hero-UI hides, the loot
    // close -- had already declined to install ("this side is the none"). Seen in
    // 0.7.2-dev manual play: the monster's turn came and no prompt ever opened.
    // So they install again the moment the panel makes this game the guest.
    ddc::SetOnRoleChosen([](ddc::Role r) {
        if (r == ddc::Role::Guest) InstallGuestOnlyParts();
    });

    // The guest joins; the host is the thing being joined. Deriving this from
    // the role removes the last per-side ini value.
    const int join_mode =
        (ddc::CurrentRole() == ddc::Role::Guest)
            ? RoleInt("DD_COOP_JOIN_MODE", "net", "join_mode", 1)
            : 0;
    ddc::InstallJoin(join_mode,
                     IniInt("net", "join_state", 24),
                     // No slot until the host's save arrives and the guest
                     // picks one; it never loads a slot it was merely told.
                     -1);
    // Developer test only; the release ini has no [diag] section.
    if (IniInt("diag", "host_autoload", 0) == 1 && ddc::CurrentRole() == ddc::Role::Host) {
        ddc::JoinHostAutoload(RoleInt("DD_COOP_HOST_PROFILE", "net", "host_profile", 0));
    }

    ddc::InstallHoverProbe(IniInt("probe", "hover_probe", 0));

    // Percentages, so the ini stays integers. Calibrated against where the party
    // actually renders -- see the cursor x logged on every pick.
    ddc::SetPartyBand(IniInt("net", "party_left_pct", 6) / 100.0,
                      IniInt("net", "party_right_pct", 46) / 100.0);

    if (IniInt("net", "input_gate", 1)) {
        ddc::InstallInputGate();
    }

    // The frame loop: every per-frame job of the mod. Not switchable -- without it
    // nothing else runs (it used to sit behind [probe] mp_probe).
    bool whole = false;
    if (g_resolver.module_base() || g_resolver.Init()) {
        whole = ddc::InstallFrameHook(g_resolver);
    } else {
        ddc::Logf("resolver failed to initialise -- the frame hook is not installed and the "
                  "mod cannot run");
    }

    if (whole && IniInt("diag", "test_startup_partial", 0)) {   // tests only
        ddc::Logf("start-up: TEST -- acting as if start-up stopped part-way");
        whole = false;
    }
    ddc::NetSetModReady(whole);
    if (!whole) {
        ddc::Logf("START-UP STOPPED PART-WAY -- co-op stays off in this game (no hosting, no "
                  "joining): a half-installed mod would only desync. Restart the game");
    } else if (g_start_net) {
        ddc::NetStart(g_start_port, g_start_ip);
    }
    ddc::Logf("init complete");
    return 0;
}

} // namespace

extern "C" __declspec(dllexport)
BOOL WINAPI MiniDumpWriteDump(HANDLE process, DWORD pid, HANDLE file, DWORD type,
                              void* exception_param, void* user_stream_param,
                              void* callback_param) {
    using Fn = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, DWORD, void*, void*, void*);
    static Fn real = nullptr;
    if (!real) {
        if (!g_real_dbghelp) {
            char path[MAX_PATH];
            UINT len = GetSystemDirectoryA(path, MAX_PATH);
            if (len && len < MAX_PATH - 16) {
                strncat_s(path, "\\dbghelp.dll", _TRUNCATE);
                g_real_dbghelp = LoadLibraryA(path);
            }
        }
        if (g_real_dbghelp) {
            real = reinterpret_cast<Fn>(GetProcAddress(g_real_dbghelp, "MiniDumpWriteDump"));
        }
    }
    if (!real) return FALSE;
    return real(process, pid, file, type, exception_param, user_stream_param, callback_param);
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    switch (reason) {
    case DLL_PROCESS_ATTACH: {
        DisableThreadLibraryCalls(module);
        // Must happen here, synchronously, before the game's entry point: the
        // single-instance check runs during startup, long before the delayed
        // init thread below would get a chance. It is only an IAT write, which
        // is safe under the loader lock.
        // Steam's Play button with [coop] auto_launch=1: become the host before
        // anything reads the role. Environment writes only.
        // First: on a Darkest.exe the mod was not made for, nothing that
        // depends on this build's layout is allowed to start. The window hook
        // below still goes in, so the panel can say why.
        ddc::CheckGameBuild();
        if (ddc::GameBuildSupported()) {
#ifdef DDCOOP_DEV
            ddc::u8::TestDocumentsForTheGame();
#endif
            ddc::BootstrapAutoHost();
            // Co-op saves in their own folder, switched on before the game can
            // read a single save -- the init thread below starts seconds later.
            if (ddc::InstallSaveRedirect(IniInt("net", "coop_folder", 1) != 0)) {
                // A game started as a guest (Splitscreen's second window, a copy
                // that restarted itself to join) has its own folder from here on.
                ddc::SaveAreaAtStartup();
            }
            // AND local saves, here rather than in the init thread. The front
            // end builds its list of save slots during startup, and the flag was
            // still on Steam storage when it did -- so the list described Steam
            // Cloud, not the co-op folder, and a campaign sitting in the folder
            // was "no occupied save slot". It is only a byte in the image.
            ddc::InstallStorageMode(IniInt("net", "local_saves", 1));
            ddc::StartSteamSavesWatch();
            ddc::InstallInstanceBypassIfGuest();
        }
        // Same reasoning, same place: SDL_CreateWindow runs long before the
        // delayed init thread, and an IAT write is safe here.
        ddc::InstallWindowLabel();
        HANDLE t = CreateThread(nullptr, 0, InitThread, nullptr, 0, nullptr);
        if (t) CloseHandle(t);
        break;
    }
    case DLL_PROCESS_DETACH:
        ddc::CrashInfoCleanExit();
        ddc::LogClose();
        break;
    default:
        break;
    }
    return TRUE;
}
