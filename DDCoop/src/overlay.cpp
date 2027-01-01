// overlay.cpp -- the in-game co-op panel.
//
// Hosting and joining, invites, teams, co-op saves, fight and sync options, the bug report,
// and the notices drawn over the game. Drawn with ImGui on the game's own GL context.

#include "append.h"
#include "overlay.h"
#include "ini_gate.h"
#include "resync.h"
#include "autolaunch.h"
#include "hero_say.h"
#include "update_check.h"
#include "coop_slots.h"
#include "dlc_check.h"
#include "game_version.h"
#include "seats.h"
#include "input_gate.h"
#include "join.h"
#include "version.h"

#include <windows.h>
#include <cfloat>
#include <cstdio>
#include <cstring>

#include "../../third_party/imgui/imgui.h"
#include "../../third_party/imgui/backends/imgui_impl_sdl2.h"
#include "../../third_party/imgui/backends/imgui_impl_opengl3.h"
#include <SDL.h>

#include "action.h"
#include "battle_probe.h"
#include "bug_report.h"
#include "shared_log.h"
#include "camp_ask.h"
#include "prop_ask.h"
#include "controller.h"
#include "desync.h"
#include "log.h"
#include "art.h"
#include "hero_ai.h"
#include "monster_control.h"
#include "monster_panel.h"
#include "monster_tooltip.h"
#include "monster_prompt.h"
#include "monster_view.h"
#include "game_state.h"
#include "hamlet_cursors.h"
#include "hamlet_mirror.h"
#include "player_names.h"
#include "player_places.h"
#include "mod_check.h"
#include "net.h"
#include "net_auth.h"
#include "remote.h"
#include "screenshot.h"
#include "sync_barrier.h"
#include "steam_link.h"

namespace ddc {
namespace {

bool g_enabled = false;
bool g_inited = false;
bool g_visible = true;
SDL_Window* g_window = nullptr;

// Editable fields. Seeded from the ini values the transport actually used, so
// the panel shows the truth on the first frame rather than placeholders.
char g_host_ip[64] = "127.0.0.1";
int  g_port = 27351;
char g_password[64] = "";
bool g_show_password = false;
// ADDRESSES ARE HIDDEN ON SCREEN (2026-10-23: "displaying IPs can be
// dangerous if someone is streaming"). Shown only while the player ticks the box.
bool g_show_addresses = false;
const char* g_steam_note = nullptr;
const char* OnScreen(const char* ip) {
    return g_show_addresses || !ip || strcmp(ip, "127.0.0.1") == 0 ? ip : "(hidden)";
}

// ---- Connection panel ---------------------------------------------------
//
// Choose where to connect and actually connect. The address and port are read
// from ddcoop.ini at startup and written back whenever Connect is pressed, so
// a player types them once. The role (host / guest) is decided at launch -- it
// shapes how the whole mod installs itself -- so it is chosen here for the
// NEXT launch.
void IniPath(char* out, size_t n) {
    GetModuleFileNameA(nullptr, out, static_cast<DWORD>(n));
    char* slash = strrchr(out, '\\');
    if (slash) slash[1] = '\0';
    strncat_s(out, n, "ddcoop.ini", _TRUNCATE);
}

void LoadConnectionSettings() {
    static bool done = false;
    if (done) return;
    done = true;
    char ini[MAX_PATH] = {};
    IniPath(ini, sizeof(ini));
    DdcIniStr("net", "host_ip", "127.0.0.1", g_host_ip, sizeof(g_host_ip), ini);
    g_port = static_cast<int>(DdcIniInt("net", "port", 27351, ini));
    DdcReadPassword(g_password, sizeof(g_password), ini);
}

void SaveConnectionSettings() {
    char ini[MAX_PATH] = {};
    IniPath(ini, sizeof(ini));
    char port[16] = {};
    sprintf_s(port, sizeof(port), "%d", g_port);
    WritePrivateProfileStringA("net", "host_ip", g_host_ip, ini);
    WritePrivateProfileStringA("net", "port", port, ini);
    WritePrivateProfileStringA("net", "password", g_password, ini);
    AuthSetPassword(g_password);
}

void RememberRole(const char* role) {
    // A RELEASE NEVER CONNECTS BY ITSELF. The role used to be written here and
    // read at the next launch, so a game started the day after a session came up
    // hosting, or dialling yesterday's host, once. A release build neither writes
    // it nor reads it (ini_gate.h): a launched game has no role until Host or
    // Join is pressed. (The one restart a Join makes carries its role in the
    // environment of that restart, not in the file.)
    if (!DdcDevBuild()) return;
    char ini[MAX_PATH] = {};
    IniPath(ini, sizeof(ini));
    WritePrivateProfileStringA("coop", "role", role, ini);
}

// Host and guest may only trade places at the main menu: switching with a
// campaign loaded would pull the rug out from under both games.
bool AtMainMenu() {
    const int s = CurrentGameState();
    return s <= 0 || s == 22 || s == 23 || s == 24;
}

void StartHosting() {
    SteamLinkStop();
    SaveConnectionSettings();
    SetRole(Role::Host);
    JoinSetMode(0);
    NetConnect(nullptr, static_cast<uint16_t>(g_port));
}

void StartJoining() {
    if (!JoiningIsSafe()) {
        Logf("panel: NOT joining -- a campaign is open here. Return to the main menu first");
        return;
    }
    SteamLinkStop();
    SaveConnectionSettings();
    SetRole(Role::Guest);
    JoinSetMode(1);
    RememberRole("guest");
    NetConnect(g_host_ip, static_cast<uint16_t>(g_port));
}

} // namespace

void JoinThroughBridge(uint16_t local_port, const char* password) {
    LoadConnectionSettings();
    strncpy_s(g_password, password ? password : "", _TRUNCATE);
    SaveConnectionSettings();
    SetRole(Role::Guest);
    JoinSetMode(1);
    NetConnect("127.0.0.1", local_port);
}

namespace {

// Steam: invite friends (host), or join from an invite (guest). Shown only when
// Steam is running; joining by IP below is unchanged.
void SteamPanel(bool hosting, bool can_switch) {
    if (!SteamLinkReady()) return;
    const char* status = SteamLinkStatus();
    if (status[0]) ImGui::TextColored(ImVec4(0.55f, 0.8f, 1.0f, 1.0f), "%s", status);
    if (hosting) {
        if (ImGui::Button("Invite Steam friends", ImVec2(150, 0)) && !SteamInviteFriends()) {
            g_steam_note = "The Steam overlay is off for this game. Use Copy invite and send "
                           "it to your friend instead.";
        }
        ImGui::SameLine();
        if (ImGui::Button("Copy invite", ImVec2(150, 0))) {
            char text[256] = {};
            if (SteamInviteText(text, sizeof(text))) {
                ImGui::SetClipboardText(text);
                g_steam_note = "Invite copied. Your friend copies it and presses Paste invite. "
                               "It lets them in without the password -- send it only to them.";
                SecureZeroMemory(text, sizeof(text));
            }
        }
        if (ImGui::Button("New invite code", ImVec2(150, 0))) {
            SteamNewInviteCode();
            g_steam_note = "New code made. Invites you sent before no longer work; players who are "
                           "already here stay.";
        }
        ImGui::SameLine();
        ImGui::TextDisabled("stops old invites");
        bool friends = SteamFriendsCanJoin();
        if (ImGui::Checkbox("Steam friends can join from my profile", &friends)) {
            SteamSetFriendsCanJoin(friends);
        }
    } else if (CurrentRole() != Role::Host || can_switch) {
        ImGui::BeginDisabled(!can_switch);
        if (ImGui::Button("Paste invite", ImVec2(150, 0))) {
            const char* clip = ImGui::GetClipboardText();
            g_steam_note = clip && SteamJoinFromText(clip)
                               ? ""
                               : "That is not a co-op invite. Ask the host to press Copy invite.";
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("or accept a Steam invite -- no IP or password needed");
    }
    if (g_steam_note && g_steam_note[0]) ImGui::TextWrapped("%s", g_steam_note);
}

// Host: the players who are away. Their number, team and heroes wait for them until this is pressed.
void KeptPlaces() {
    bool any = false;
    for (uint8_t p = 1; p < kMaxPlayers; ++p) {
        if (!PlaceKept(p) || PlayerPresent(p)) continue;
        if (!any) {
            ImGui::SeparatorText("Away");
            ImGui::TextWrapped("These players keep their place, team and heroes until they are back. Free a "
                               "place if somebody is not coming back; the next new player gets it.");
        }
        any = true;
        ImGui::PushID(200 + p);
        if (ImGui::Button("Free this place")) FreePlace(p);
        ImGui::SameLine();
        ImGui::TextUnformatted(DisplayName(p));
        if (PlaceName(p)[0]) {
            ImGui::SameLine();
            ImGui::TextDisabled("%s", PlayerName(p));
        }
        ImGui::PopID();
    }
}

// Teams and seats (seats.h). Three groups -- Heroes, Monsters, Spectators --
// with each player's name as a button the host clicks to move them on, and
// under Heroes and Monsters the units with their owners. The host passes any
// unit to a teammate; a player passes their own.
void TeamsPanel() {
    const bool host = CurrentRole() == Role::Host;
    const ImVec4 mine_col(0.30f, 0.55f, 0.30f, 1.0f);
    const ImVec4 other_col(0.35f, 0.35f, 0.45f, 1.0f);
    const ImVec4 game_col(0.45f, 0.30f, 0.30f, 1.0f);
    const ImVec4 absent_col(0.22f, 0.22f, 0.26f, 1.0f);
    UnitRow rows[16] = {};
    const int n = SeatUnitRows(rows, 16);

    for (int ti = 0; ti < 3; ++ti) {
        const Team team = static_cast<Team>(ti);
        ImGui::SeparatorText(TeamName(team));
        // The players in this group.
        bool any = false;
        for (uint8_t p = 0; p < kMaxPlayers; ++p) {
            // The host sees the first four places, so the teams can be set before
            // the others join; places 5-8 appear as those players join (up to 8).
            // A guest sees who is there.
            const bool here = PlayerPresent(p);
            if (!here && (!host || (p >= kStartingPlayers && !PlaceKept(p)))) continue;
            if (PlayerTeam(p) != team) continue;
            // Side by side while they fit, then on the next line.
            if (any) {
                ImGui::SameLine();
                if (ImGui::GetContentRegionAvail().x < 120.0f) ImGui::NewLine();
            }
            any = true;
            ImGui::PushID(100 + p);
            char label[96] = {};
            const bool spectating = here && team != Team::Spectators && PlayerSpectating(p);
            const Team wanted = PlayerTeamWanted(p);
            if (wanted != team) {
                sprintf_s(label, sizeof(label), "%s -> %s after this fight",
                          p == MyPlayer() ? "You" : DisplayName(p), TeamName(wanted));
            } else {
                sprintf_s(label, sizeof(label), "%s%s", p == MyPlayer() ? "You" : DisplayName(p),
                          !here ? (PlaceKept(p) ? " (away)" : " (not here yet)") : spectating ? " (watching)" : "");
            }
            ImGui::PushStyleColor(ImGuiCol_Button, p == MyPlayer() ? mine_col
                                                   : here ? other_col : absent_col);
            ImGui::BeginDisabled(!host);
            if (ImGui::Button(label)) CyclePlayerTeam(p);
            ImGui::EndDisabled();
            ImGui::PopStyleColor();
            ImGui::PopID();
        }
        if (!any) {
            ImGui::TextDisabled(team == Team::Monsters ? "nobody -- the game plays the monsters"
                                                       : "nobody");
        }
        if (team == Team::Spectators) break;
        // The units this group commands.
        for (int i = 0; i < n; ++i) {
            if (rows[i].is_hero != (team == Team::Heroes)) continue;
            ImGui::PushID(static_cast<int>(rows[i].wire_guid));
            const bool mine = rows[i].seat == MyPlayer();
            const bool game = rows[i].seat == kGameSeat;
            ImGui::PushStyleColor(ImGuiCol_Button, game ? game_col : (mine ? mine_col : other_col));
            const bool can = rows[i].changeable && !game && (host || mine);
            ImGui::BeginDisabled(!can);
            if (ImGui::Button(mine ? "You" : DisplayName(rows[i].seat), ImVec2(90, 0))) {
                PassUnit(rows[i].wire_guid);
            }
            ImGui::EndDisabled();
            ImGui::PopStyleColor();
            ImGui::SameLine();
            ImGui::TextUnformatted(rows[i].name[0] ? rows[i].name : "?");
            ImGui::PopID();
        }
        if (team == Team::Heroes && n == 0) {
            ImGui::TextDisabled("The heroes appear once the party is in the dungeon.");
        }
    }
    ImGui::Separator();
    if (host) {
        ImGui::TextWrapped("Click a player to move them to the next group. You can set "
                           "all four places before anyone joins: each player arrives on "
                           "the team chosen here. A player who is in a fight moves when "
                           "that fight is over.");
        ImGui::TextDisabled("Click an owner to pass the unit on.");
        KeptPlaces();
    } else {
        ImGui::TextDisabled("The host decides the groups. Click one of your own units to "
                            "pass it to a teammate.");
    }
}

// The role follows what the player does: Host a game makes this game the host,
// Join a game makes it the guest. The choice is remembered, so the next launch
// starts the same way.
void ConnectionPanel(bool connected) {
    LoadConnectionSettings();
    const Role role = CurrentRole();
    const ImVec4 green(0.4f, 1.0f, 0.4f, 1.0f);
    const ImVec4 red(1.0f, 0.45f, 0.45f, 1.0f);
    char ip[64] = {};
    int port = 0;
    NetTarget(ip, sizeof(ip), &port);
    const bool off = NetManuallyOff();
    const bool can_switch = role == Role::None || AtMainMenu() || off;
    if (role == Role::Guest && NetAuthError()[0]) {
        ImGui::PushStyleColor(ImGuiCol_Text, red);
        ImGui::TextWrapped("%s", NetAuthError());
        ImGui::PopStyleColor();
    }
    if (role == Role::Host && NetHostError()[0]) {
        ImGui::PushStyleColor(ImGuiCol_Text, red);
        ImGui::TextWrapped("%s", NetHostError());
        ImGui::PopStyleColor();
    }

    if (role == Role::None) {
        ImGui::TextWrapped("Not in a co-op game. Host one, or join a friend's.");
    } else if (connected) {
        if (role == Role::Host) ImGui::TextColored(green, "HOST - guest connected");
        else if (SteamGuestActive()) ImGui::TextColored(green, "GUEST - connected through Steam");
        else ImGui::TextColored(green, "GUEST - connected to %s:%d", OnScreen(ip), port);
    } else if (off) {
        ImGui::TextColored(red, "%s - disconnected", RoleName(role));
    } else if (role == Role::Host) {
        if (NetListening()) ImGui::Text("HOST - waiting for a guest on port %d", port);
        else ImGui::TextColored(red, "HOST - could not open port %d (in use?)", port);
    } else if (SteamGuestActive()) {
        ImGui::Text("GUEST - joining through Steam ...");
    } else {
        ImGui::Text("GUEST - connecting to %s:%d ...", OnScreen(ip), port);
    }
    SteamPanel(role == Role::Host && !off && NetListening(), can_switch);

    ImGui::InputInt("Port", &g_port);
    ImGui::InputText("Host IP", g_host_ip, sizeof(g_host_ip),
                     ImGuiInputTextFlags_CharsDecimal |
                         (g_show_addresses ? 0 : ImGuiInputTextFlags_Password));
    ImGui::SameLine();
    ImGui::Checkbox("Show##ip", &g_show_addresses);
    // THE SESSION PASSWORD (net_auth.h). Every player types the host's; a game
    // with another one is turned away, and the link is encrypted with it.
    ImGui::InputText("Password", g_password, sizeof(g_password),
                     g_show_password ? 0 : ImGuiInputTextFlags_Password);
    ImGui::SameLine();
    ImGui::Checkbox("Show", &g_show_password);
    if (ImGui::Button("New code", ImVec2(150, 0))) {
        AuthNewCode(g_password, sizeof(g_password));
        g_show_password = true;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("give it to the players you invite");
    const bool port_ok = g_port >= 1 && g_port <= 65535;
    const bool ip_ok = NetValidIp(g_host_ip);
    bool pw_ok = false;
    for (const char* c = g_password; *c; ++c) {
        if (*c != ' ' && *c != '-') pw_ok = true;
    }
    if (!port_ok) ImGui::TextColored(red, "Port must be 1-65535");
    if (!pw_ok) {
        ImGui::TextColored(red, "A password is needed to host or join. Host: press New code "
                                "(or type your own -- not one you use anywhere else). Guest: "
                                "type the host's.");
    } else {
        // A short password someone chose can be guessed offline from a recorded handshake; a
        // generated code cannot (net_auth.h). Counted the way the key sees it.
        int n = 0;
        for (const char* c = g_password; *c; ++c) {
            if (*c != ' ' && *c != '-' && *c != '	') ++n;
        }
        if (n < 12) {
            ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f),
                               "This password is short -- someone could guess it. Press New code "
                               "for a safe one.");
        }
    }

    const bool hosting = role == Role::Host && !off;
    const bool joined = role == Role::Guest && !off;

    // Host a game
    if (hosting) {
        if (ImGui::Button("Stop hosting", ImVec2(150, 0))) NetDisconnect();
        ImGui::SameLine();
        if (ImGui::Button("Restart hosting", ImVec2(150, 0)) && port_ok && pw_ok) StartHosting();
    } else {
        ImGui::BeginDisabled(!port_ok || !pw_ok || !can_switch);
        if (ImGui::Button("Host a game", ImVec2(150, 0))) {
            StartHosting();
            RememberRole("host");
        }
        ImGui::EndDisabled();
    }

    // Join a game
    if (joined) {
        if (ImGui::Button("Disconnect", ImVec2(150, 0))) NetDisconnect();
        ImGui::SameLine();
        if (ImGui::Button("Reconnect", ImVec2(150, 0)) && port_ok && ip_ok && pw_ok) StartJoining();
    } else {
        ImGui::BeginDisabled(!port_ok || !ip_ok || !pw_ok || !can_switch || !JoiningIsSafe());
        if (ImGui::Button("Join a game", ImVec2(150, 0))) StartJoining();
        ImGui::EndDisabled();
        if (!ip_ok) {
            ImGui::SameLine();
            ImGui::TextDisabled("type the host's IP above");
        } else if (GuestSaveArea() == 0) {
            ImGui::SameLine();
            ImGui::TextDisabled("the game restarts once to load the host's campaign");
        }
    }
    // Said before it happens: a window that closes without a word looks like a
    // crash (hand test 2026-10-10: "why do all 3 guests quit out").
    if (GuestSaveAreaAdoptedLate()) {
        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f),
                           "This game closes and reopens once when the host's campaign "
                           "arrives. That is expected: it then loads the campaign by itself.");
    }

    // The guest's way out of a campaign: its own "Return to Main Menu" sits
    // behind the follower hold, and a guest that wants to stop following (or to
    // let the host restore a save point) needs one reliable command.
    if (role == Role::Guest) {
        ImGui::BeginDisabled(CurrentCampaignSlot() < 0);
        if (ImGui::Button("Leave to main menu", ImVec2(150, 0))) LeaveToMainMenu();
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("stops following; press Join to come back");

        // The game's own screens the follower hold would otherwise swallow --
        // the quest-complete prompt above all.
        if (ImGui::Button(GuestInputReleased() ? "Hold my input again" : "Let me click",
                          ImVec2(150, 0))) {
            ReleaseGuestInput();
        }
        ImGui::SameLine();
        if (GuestInputReleased()) {
            ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.35f, 1.0f),
                               "your clicks reach the game until the next fight or screen");
        } else {
            ImGui::TextDisabled("or press F10 -- for \"keep adventuring\" and the like");
        }
    }

    // Splitscreen: both players on one PC
    ImGui::BeginDisabled(!port_ok || role == Role::Guest || !can_switch);
    if (ImGui::Button("Splitscreen", ImVec2(150, 0))) {
        if (!hosting) StartHosting();
        RememberRole("local");
        LaunchLocalGuestWindow();
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("hosts and opens the guest window here");

    if (!can_switch) {
        ImGui::TextDisabled("Return to the main menu to switch between hosting and joining.");
    } else if (!joined && !JoiningIsSafe()) {
        ImGui::TextDisabled("To join a game, return to the main menu first: a campaign is open here.");
    }

    if (role == Role::Host) {
        char addrs[6][64] = {};
        const int n = NetLocalAddresses(addrs, 6);
        ImGui::Separator();
        ImGui::TextDisabled("Give your guest one of these (same network / VPN):");
        for (int k = 0; k < n; ++k) ImGui::BulletText("%s : %d", OnScreen(addrs[k]), g_port);
        if (n && !g_show_addresses) {
            ImGui::TextDisabled("Addresses are hidden (safe for streaming): tick Show next to "
                                "Host IP to see them.");
        }
        ImGui::TextDisabled("Over the internet: your public IP, with the port forwarded.");
    }
}

// ---- Co-op saves panel --------------------------------------------------
//
// What is in the co-op folder, and a way to bring one of the player's own
// campaigns into it. Imports COPY; the original save is never touched.
CoopSlotInfo g_slots[kCoopSlots];
DWORD g_slots_at = 0;
ImportSource g_sources[40];
int g_source_count = -1;
char g_import_msg[200] = "";
bool g_import_done = false;

void CoopSavesPanel() {
    const DWORD now = GetTickCount();
    if (!g_slots_at || now - g_slots_at > 3000) {
        for (int s = 0; s < kCoopSlots; ++s) DescribeCoopSlot(s, &g_slots[s]);
        g_slots_at = now;
    }
    ImGui::TextWrapped("Co-op campaigns are kept in Documents\\Darkest\\DDCoop, apart from "
                       "your own saves. The game's menu shows these while the mod is "
                       "installed; remove the mod and your own saves are back.");
    const char* status = GuestSlotStatus();
    if (status[0]) ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f), "%s", status);

    if (ImGui::BeginTable("coopslots", 3, ImGuiTableFlags_SizingFixedFit)) {
        for (int s = 0; s < kCoopSlots; ++s) {
            const CoopSlotInfo& i = g_slots[s];
            if (!i.has_campaign) continue;
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::Text("Slot %d", s + 1);
            ImGui::TableNextColumn();
            ImGui::Text("%s", i.estate[0] ? i.estate : "(unnamed)");
            ImGui::TableNextColumn();
            if (i.guest_copy) ImGui::TextDisabled("a host's campaign");
            else if (i.hosted) ImGui::TextDisabled("you host this");
            else ImGui::TextDisabled("yours");
        }
        ImGui::EndTable();
    }
    int free_slots = 0;
    for (int s = 0; s < kCoopSlots; ++s) free_slots += g_slots[s].has_campaign ? 0 : 1;
    ImGui::TextDisabled("%d of %d slots free", free_slots, kCoopSlots);

    // Save points: come back to a fight or a dungeon entrance later. A fight
    // cannot be replayed once it is over, so testing anything in battle meant
    // walking to the next one.
    if (ImGui::TreeNode("Save points")) {
        static char sp_name[kSavePointNameLen] = "";
        static char sp_msg[200] = "";
        static char sp_list[kMaxSavePoints][kSavePointNameLen] = {};
        static int sp_count = -1;
        static bool sp_restored = false;
        if (sp_count < 0) sp_count = ListSavePoints(sp_list, kMaxSavePoints);
        const int slot = CurrentCampaignSlot();

        // Overwriting and deleting both ask first. A save point is the only
        // copy of a moment that cannot be played again -- a fight already
        // joined, a dungeon already entered -- so a mistyped name or a misread
        // row would cost the run that produced it, and there is no undo.
        static char sp_confirm[kSavePointNameLen] = "";   // name awaiting overwrite
        static char sp_delete[kSavePointNameLen] = "";    // name awaiting delete

        ImGui::InputText("Name", sp_name, sizeof(sp_name));
        const bool taken = sp_name[0] && SavePointExists(sp_name);
        ImGui::BeginDisabled(slot < 0 || !sp_name[0]);
        if (ImGui::Button(taken ? "Overwrite..." : "Save this moment", ImVec2(160, 0))) {
            if (taken) {
                strncpy_s(sp_confirm, sizeof(sp_confirm), sp_name, _TRUNCATE);
            } else {
                sp_confirm[0] = '\0';
                SaveSavePoint(sp_name, slot, sp_msg, sizeof(sp_msg));
                sp_count = ListSavePoints(sp_list, kMaxSavePoints);
            }
        }
        ImGui::EndDisabled();
        if (slot < 0) {
            ImGui::SameLine();
            ImGui::TextDisabled("load a campaign first");
        }
        if (sp_confirm[0]) {
            ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.4f, 1.0f),
                               "\"%s\" already exists. Replace it?", sp_confirm);
            ImGui::TextDisabled("the moment it holds now is gone for good");
            if (ImGui::SmallButton("Yes, replace it")) {
                SaveSavePoint(sp_confirm, slot, sp_msg, sizeof(sp_msg));
                sp_count = ListSavePoints(sp_list, kMaxSavePoints);
                sp_confirm[0] = '\0';
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Keep what is there")) sp_confirm[0] = '\0';
        }
        for (int i = 0; i < sp_count; ++i) {
            ImGui::PushID(i);
            // Loading works at the main menu too: with no campaign loaded the
            // save point names the slot it came from.
            if (ImGui::SmallButton("Load")) {
                sp_restored = LoadSavePoint(sp_list[i], slot, sp_msg, sizeof(sp_msg));
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Delete")) {
                strncpy_s(sp_delete, sizeof(sp_delete), sp_list[i], _TRUNCATE);
            }
            ImGui::SameLine();
            ImGui::Text("%s", sp_list[i]);
            // When it was taken and where, so the list can be chosen from
            // rather than remembered.
            {
                char when[32] = {}, where[40] = {};
                if (SavePointInfo(sp_list[i], when, sizeof(when), where, sizeof(where))) {
                    ImGui::SameLine();
                    if (where[0]) {
                        ImGui::TextDisabled("   %s  in %s", when, where);
                    } else {
                        ImGui::TextDisabled("   %s", when);
                    }
                }
            }
            if (sp_delete[0] && strcmp(sp_delete, sp_list[i]) == 0) {
                ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.4f, 1.0f),
                                   "Delete \"%s\" for good?", sp_delete);
                if (ImGui::SmallButton("Yes, delete it")) {
                    DeleteSavePoint(sp_delete, sp_msg, sizeof(sp_msg));
                    sp_count = ListSavePoints(sp_list, kMaxSavePoints);
                    sp_delete[0] = '\0';
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("Cancel")) sp_delete[0] = '\0';
            }
            ImGui::PopID();
        }
        if (sp_count == 0) ImGui::TextDisabled("No save points yet.");
        if (sp_msg[0]) ImGui::TextWrapped("%s", sp_msg);
        if (sp_restored && ImGui::Button("Restart the game now", ImVec2(200, 0))) {
            // A tag that changes, so restoring a second save point in one
            // session is not mistaken for a restart loop.
            RestartGame("a save point was restored",
                        2000 + static_cast<int>((GetTickCount() / 1000) % 900));
        }
        ImGui::TextDisabled("Save needs a campaign loaded; Load works here or at the menu. "
                            "Overwrite and Delete both ask first.");
        ImGui::TreePop();
    }

    if (ImGui::TreeNode("Import one of your campaigns")) {
        if (g_source_count < 0 || ImGui::SmallButton("Refresh list")) {
            g_source_count = ListImportSources(g_sources, 40);
        }
        if (g_source_count == 0) ImGui::TextDisabled("No campaigns found on this PC.");
        for (int k = 0; k < g_source_count; ++k) {
            const ImportSource& src = g_sources[k];
            ImGui::PushID(k);
            ImGui::BeginDisabled(free_slots == 0);
            if (ImGui::SmallButton("Import")) {
                const int slot = ImportCampaign(src, g_import_msg, sizeof(g_import_msg));
                g_import_done = slot >= 0;
                g_slots_at = 0;
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::Text("%s  (%s, slot %d)", src.estate, src.where, src.slot + 1);
            ImGui::PopID();
        }
        if (g_import_msg[0]) ImGui::TextWrapped("%s", g_import_msg);
        if (g_import_done) {
            ImGui::TextWrapped("The game lists save slots when it starts, so restart it to "
                               "see the imported campaign.");
            if (ImGui::Button("Restart the game now", ImVec2(200, 0))) {
                RestartGame("a campaign was imported", 1000 + static_cast<int>(now % 1000));
            }
        }
        ImGui::TextDisabled("Importing copies the campaign; the original stays as it is.");
        ImGui::TreePop();
    }
}

unsigned long g_frames = 0;

const char* TurnOwnerText() {
    switch (CurrentTurnInput()) {
    case TurnInput::Local:  return "YOURS";
    case TurnInput::Remote: return "PARTNER'S";
    case TurnInput::Unknown: return "unknown";
    default: return "-";
    }
}

// "1,2" from a rank bitmask. Ranks are 1-based on screen and 0-based in the
// mask, which is exactly the sort of off-by-one worth doing in one place.
void RankList(unsigned mask, char* out, size_t n) {
    out[0] = 0;
    int w = 0;
    for (int b = 0; b < 4; ++b) {
        if (!(mask & (1u << b))) continue;
        w = AppendF(out, n, w, "%s%d", w ? "," : "", b + 1);
    }
    if (!w) snprintf(out, n, "-");
}

// The monster order panel: what player 2 is being asked, and what the options
// actually do.
//
// Names are absent on purpose. A skill in memory carries an id (a 32-bit hash),
// its launch and target rank masks, and a needs-targets flag -- but no name
// string; the names live in the .info.darkest data files. What IS readable is
// the part that decides the choice: whether a skill can be used from where the
// monster stands, and which ranks it can reach.
void DrawMonsterPrompt() {
    const MonsterPrompt& p = CurrentMonsterPrompt();
    if (!p.active) return;

    ImGui::SetNextWindowSize(ImVec2(430, 0), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(12, 300), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Your monster's turn", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::End();
        return;
    }

    char here[16];
    RankList(p.rank_mask, here, sizeof(here));
    ImGui::Text("%s", p.name);
    ImGui::SameLine();
    ImGui::TextDisabled("(standing in rank %s)", here);
    ImGui::Separator();

    if (ImGui::BeginTable("skills", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthFixed, 34.0f);
        ImGui::TableSetupColumn("Use from", ImGuiTableColumnFlags_WidthFixed, 66.0f);
        ImGui::TableSetupColumn("Hits", ImGuiTableColumnFlags_WidthFixed, 54.0f);
        ImGui::TableSetupColumn("Kind", ImGuiTableColumnFlags_WidthFixed, 60.0f);
        ImGui::TableSetupColumn("Skill id");
        ImGui::TableHeadersRow();

        for (int i = 0; i < p.count; ++i) {
            const PromptSkill& sk = p.skills[i];
            char launch[16], target[16];
            RankList(sk.launch_mask, launch, sizeof(launch));
            RankList(sk.target_mask, target, sizeof(target));

            const bool picked = (p.chosen == i);
            const ImVec4 col = picked ? ImVec4(0.4f, 1.0f, 0.4f, 1.0f)
                             : sk.legal ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f)
                                        : ImVec4(0.55f, 0.55f, 0.55f, 1.0f);

            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextColored(col, "%d", i + 1);
            ImGui::TableNextColumn();
            ImGui::TextColored(col, "%s", launch);
            ImGui::TableNextColumn();
            ImGui::TextColored(col, "%s", target);
            ImGui::TableNextColumn();
            ImGui::TextColored(col, "%s", sk.needs_targets ? "attack" : "no target");
            ImGui::TableNextColumn();
            ImGui::TextColored(col, "%d", sk.id);

            if (!sk.legal && ImGui::IsItemHovered()) {
                ImGui::SetTooltip("Unusable from rank %s -- this skill needs the monster "
                                  "to be in rank %s", here, launch);
            }
        }
        ImGui::EndTable();
    }

    ImGui::Separator();
    if (p.awaiting_target) {
        ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f),
                           "Skill %d chosen -- now CLICK A HERO to target (or press 1-4)",
                           p.chosen + 1);
    } else {
        ImGui::TextColored(ImVec4(1.0f, 0.9f, 0.4f, 1.0f),
                           "Press a number to choose a skill.  Greyed rows are unusable "
                           "from this rank.");
    }
    ImGui::TextDisabled("ESC hands the turn to the AI.");
    ImGui::End();
}

// Two windows, not one.
//
// Connection details are setup: read once, then in the way. The monster roster
// is reference material consulted every turn. Putting them in one column meant
// the roster started halfway down the screen and the whole thing covered the
// hero portraits.
//
// Every section is a collapsing header, so what stays on screen is the player's
// choice rather than mine. ImGui remembers the open/closed state for the
// session; it is deliberately not persisted, since IniFilename is null so the
// mod never writes into the game directory.
// WAITING IS NOT FREEZING, and the screen has to say so.
//
// The barrier takes input away for up to seventeen seconds while the other side
// reloads. Without a banner that is indistinguishable from a hang, and the
// player's reasonable response to a hang is to kill the process -- which is how
// a save got corrupted earlier in this project.
//
// So it says what it is waiting for and counts the seconds, and it is drawn on
// top of everything rather than inside a collapsible panel that may be shut.
void DrawBarrierBanner() {
    if (!BarrierHolding()) return;

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImVec2 size(520.0f, 0.0f);
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + (vp->WorkSize.x - size.x) * 0.5f,
                                   vp->WorkPos.y + 90.0f),
                            ImGuiCond_Always);
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.92f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration |
                                   ImGuiWindowFlags_NoInputs |
                                   ImGuiWindowFlags_NoNav |
                                   ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("##coop_barrier", nullptr, flags)) {
        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.35f, 1.0f), "WAITING FOR THE OTHER SIDE");
        ImGui::Separator();
        ImGui::TextWrapped("%s", BarrierReason());
        ImGui::TextDisabled("input is held so the two games cannot drift apart  (%ds)",
                            BarrierHeldSeconds());
        if (CurrentRole() == Role::Host) {
            if (const char* who = BarrierWaitingFor(&DisplayName); who[0]) {
                ImGui::TextWrapped("Still loading: %s. If that game is stuck, they can close it and join "
                                   "again -- you will not have to wait for it then.", who);
            }
            ImGui::TextDisabled("F10 stops waiting and plays on without them");
        }
    }
    ImGui::End();
}

// DEVELOPER TEST ONLY ([diag] test_panel_role=join or host): press the panel's own
// Join / Host button once, at the main menu, in a game started with no role -- the
// road a player takes, without a scripted click.
void PollTestPanelRole() {
    // [diag] test_join_in_campaign=1: a host in the dungeon disconnects and presses Join.
    static int in_campaign = -1;
    if (in_campaign < 0) {
        char ini[MAX_PATH] = {};
        IniPath(ini, sizeof(ini));
        in_campaign = static_cast<int>(DdcIniInt("diag", "test_join_in_campaign", 0, ini));
    }
    if (in_campaign > 0 && CurrentGameState() == 8 && NetPlayerConnected(1) && CurrentRole() == Role::Host) {
        in_campaign = 0;
        LoadConnectionSettings();
        Logf("panel: DEVELOPER TEST -- pressing Disconnect, then Join, with a campaign open");
        NetDisconnect();
        StartJoining();
    }
    static int want = -1;
    static bool done = false;
    if (done) return;
    if (want < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        char v[16] = {};
        DdcIniStr("diag", "test_panel_role", "", v, sizeof(v), ini);
        want = _stricmp(v, "join") == 0 ? 1 : _stricmp(v, "host") == 0 ? 2 : 0;
    }
    if (want == 0 || CurrentRole() != Role::None) { done = true; return; }
    if (CurrentGameState() != 23) return;
    done = true;
    LoadConnectionSettings();      // the panel reads them when it is first drawn
    Logf("panel: DEVELOPER TEST -- pressing %s", want == 1 ? "Join" : "Host a game");
    if (want == 1) StartJoining(); else StartHosting();
}

// A save that is not being kept, or a join that cannot go ahead, is said on top of
// everything and stays until it is no longer true.
void DrawSaveProblemBanner() {
    const char* why = SaveProblem();
    if (!why || !why[0]) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImVec2 size(560.0f, 0.0f);
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + (vp->WorkSize.x - size.x) * 0.5f,
                                   vp->WorkPos.y + 170.0f),
                            ImGuiCond_Always);
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.94f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("##coop_save_problem", nullptr, flags)) {
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "CO-OP SAVES");
        ImGui::Separator();
        ImGui::TextWrapped("%s", why);
    }
    ImGui::End();
}

// The guest's own loading banner, the mirror of the one above.
//
// Same reasoning: input disappears for a stretch, and without a banner that
// reads as a hang. This one says the hold is the guest's own load rather than a
// wait on the other player, because those are different problems to the person
// looking at the screen.
void DrawGuestLoadBanner() {
    if (!GuestLoadHolding()) return;

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImVec2 size(520.0f, 0.0f);
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + (vp->WorkSize.x - size.x) * 0.5f,
                                   vp->WorkPos.y + 90.0f),
                            ImGuiCond_Always);
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.92f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration |
                                   ImGuiWindowFlags_NoInputs |
                                   ImGuiWindowFlags_NoNav |
                                   ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin("##coop_guest_load", nullptr, flags)) {
        ImGui::TextColored(ImVec4(0.55f, 0.8f, 1.0f, 1.0f), "JOINING THE HOST");
        ImGui::Separator();
        ImGui::TextWrapped("Input is held at the main menu while the join drives it, so a "
                           "click or a menu press cannot land on a screen that is about to "
                           "be replaced. Loading screens are not held.");
        ImGui::TextDisabled("it lifts by itself when the campaign opens  (%ds)   --   F10 "
                            "if you need your input back now",
                            GuestLoadHoldSeconds());
    }
    ImGui::End();
}

// A centred notice that cannot be dismissed or folded away.
void DrawNotice(const char* id, const ImVec4& color, const char* heading, const char* body,
                const char* foot) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImVec2 size(560.0f, 0.0f);
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + (vp->WorkSize.x - size.x) * 0.5f,
                                   vp->WorkPos.y + 40.0f),
                            ImGuiCond_Always);
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.94f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin(id, nullptr, flags)) {
        ImGui::TextColored(color, "%s", heading);
        ImGui::Separator();
        ImGui::TextWrapped("%s", body);
        if (foot && foot[0]) ImGui::TextDisabled("%s", foot);
    }
    ImGui::End();
}

// SHARING THE LOG IS ASKED, once, before anything is sent (shared_log.h). Drawn even with
// the panels hidden or folded: the panel starts folded, and nobody would have seen it there.
bool g_share_ask_up = false;
void DrawShareQuestion() {
    g_share_ask_up = LogSharingAsk();
    if (!g_share_ask_up) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImVec2 size(520.0f, 0.0f);
    ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + (vp->WorkSize.x - size.x) * 0.5f,
                                   vp->WorkPos.y + vp->WorkSize.y * 0.28f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(size, ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.96f);
    if (ImGui::Begin("##coop_share_ask", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.35f, 1.0f), "SHARE YOUR CO-OP LOG WITH THE PLAYERS IN THIS SESSION?");
        ImGui::Separator();
        ImGui::TextWrapped("If something goes wrong, one bug report then covers everyone. The log says what the "
                           "co-op mod did. Passwords, invite codes, IP addresses, Windows and PC names, Steam "
                           "ids and e-mail addresses are masked first.");
        ImGui::TextWrapped("It goes only to these players' games: not to a website, and not to the people who "
                           "make the mod.");
        if (ImGui::Button("Share my log", ImVec2(150, 0))) SetLogSharing(true);
        ImGui::SameLine();
        if (ImGui::Button("Don't share", ImVec2(150, 0))) SetLogSharing(false);
        ImGui::TextDisabled("Nothing is sent until you choose. Change it later in the panel (F9).");
    }
    ImGui::End();
}

// The mod is switched off on a Darkest.exe it was not made for; say so, once
// per frame, in the only place the player is guaranteed to look.
void DrawUnsupportedBuild() {
    char build[64] = {};
    GameBuildText(build, sizeof(build));
    char body[400] = {};
    sprintf_s(body, sizeof(body),
              "This copy of Darkest Dungeon (build %s) is not one DD Co-op %s was made "
              "for, so Darkest Dungeon Together is switched off. THE CAMPAIGNS YOU SEE ARE YOUR "
              "NORMAL ONES, not your co-op campaigns: what you play now is saved in them. Your co-op "
              "campaigns are safe in Documents\\Darkest\\DDCoop. Look for a mod update.", build, DDCOOP_VERSION);
    DrawNotice("##coop_unsupported", ImVec4(1.0f, 0.55f, 0.45f, 1.0f),
               "DD CO-OP IS OFF: UNSUPPORTED GAME VERSION", body,
               "To hide this, remove dbghelp.dll from the game's _windows\\win64 folder.");
}

// A turn that has stopped moving, said plainly rather than left to the log.
// WHOSE UNIT IS WHOSE, written on the fight itself: a small "P1".."P4" at the left
// end of each unit's health bar (P1 is the host). Monsters the game plays carry
// none. Beside the bar, not above it: the row above is where the engine puts a
// unit's status icons (bleed, stun, marks), and a label there would cover them.
//
// The places are the fight's own: a unit stands in one of four ranks a side, and
// the engine draws its bars at that rank's fixed spot on the screen, so the rank
// is all that is needed -- no camera. Positions are in the game's 1920x1080
// layout units, bottom-centre anchored like the rest of the fight's interface.
// Measured on a 1280x720 picture of a fight: bars 67 px wide, 97 px
// apart, hero rank 1 centred on x=517, monster rank 1 on 757.5, y=466.5.
struct OwnerLabelPlaces {
    float hero_x1;      // centre of hero rank 1's health bar
    float monster_x1;   // centre of monster rank 1's
    float dx;           // from one rank to the next
    float y;            // middle of the health bar
    float size;         // text height
    float half_bar;     // half the bar's width
};

const OwnerLabelPlaces& LabelPlaces() {
    static OwnerLabelPlaces p = {775.5f, 1136.0f, 145.5f, 700.0f, 18.0f, 50.0f};
    static bool read = false;
    if (!read) {
        read = true;
        // DEVELOPER ONLY ([diag] label_places=hx,mx,dx,y,size): for measuring the
        // places against a picture of a fight.
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        char v[96] = {};
        DdcIniStr("diag", "label_places", "", v, sizeof(v), ini);
        OwnerLabelPlaces q = p;
        if (v[0] && sscanf_s(v, "%f,%f,%f,%f,%f", &q.hero_x1, &q.monster_x1, &q.dx, &q.y,
                             &q.size) == 5) {
            p = q;
        }
    }
    return p;
}

void DrawOwnerLabels() {
    if (CurrentRole() == Role::None || !BattleIsLive() || PlayerCount() < 2) return;
    const int state = OwnBattleState();
    if (state < 5) return;
    const ControllerTable& t = BattleControllers();
    if (t.count() == 0) return;

    const OwnerLabelPlaces& pl = LabelPlaces();
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const float sx = vp->Size.x / 1920.0f, sy = vp->Size.y / 1080.0f;
    const float s = sx < sy ? sx : sy;
    const float ox = vp->Pos.x + (vp->Size.x - 1920.0f * s) * 0.5f;
    const float oy = vp->Pos.y + vp->Size.y - 1080.0f * s;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    ImFont* font = ImGui::GetFont();
    const float px = pl.size * s < 11.0f ? 11.0f : pl.size * s;

    for (int i = 0; i < t.count(); ++i) {
        const ActorSlot& a = t.slots()[i];
        const uint8_t seat = ActorSeat(a);
        if (seat >= kMaxPlayers || !a.rank_mask) continue;
        // The middle of the ranks it stands in (a large unit takes two or more).
        int ranks = 0, sum = 0;
        for (int r = 0; r < 4; ++r) {
            if (a.rank_mask & (1u << r)) { ++ranks; sum += r; }
        }
        if (!ranks) continue;
        const float mid = static_cast<float>(sum) / static_cast<float>(ranks);
        const float gx = a.is_hero ? pl.hero_x1 - mid * pl.dx : pl.monster_x1 + mid * pl.dx;

        char text[8] = {};
        sprintf_s(text, sizeof(text), "P%d", seat + 1);
        const ImVec2 sz = font->CalcTextSizeA(px, FLT_MAX, 0.0f, text);
        const ImVec2 at(ox + (gx - pl.half_bar) * s - sz.x - 6.0f,
                        oy + pl.y * s - sz.y * 0.5f);
        const bool mine = seat == MyPlayer();
        dl->AddRectFilled(ImVec2(at.x - 3.0f, at.y - 1.0f),
                          ImVec2(at.x + sz.x + 3.0f, at.y + sz.y + 1.0f),
                          IM_COL32(12, 10, 8, 200), 3.0f);
        dl->AddText(font, px, at, mine ? IM_COL32(130, 220, 130, 255)
                                       : IM_COL32(222, 200, 150, 255), text);
    }
}

void DrawStallBanner() {
    const char* why = BattleStallText();
    if (!why || !why[0]) return;
    DrawNotice("##coop_stall", ImVec4(1.0f, 0.85f, 0.35f, 1.0f), "THIS TURN IS WAITING",
               why, "Both games are running; neither can act until this turn resolves.");
}

// A player cannot load the host's campaign: a missing DLC, or it could not be saved on that
// PC (dlc_check.h). Gone on the host as soon as that player is in the campaign, or has left.
void DrawJoinProblemBanner() {
    const char* why = JoinProblem();
    if (!why || !why[0]) return;
    if (CurrentRole() == Role::Host) {
        GameStateMsg g{};
        const uint8_t p = JoinProblemPlayer();
        const bool here = PlayerPresent(p);
        const bool in = here && PlayerGameState(p, &g) && g.state >= 5 && g.state <= 20;
        if (!here || in) {
            Logf("join problem: Player %u %s -- the notice is taken down", p + 1u,
                 in ? "is in the campaign now" : "has left");
            SetJoinProblem("", "");
            return;
        }
    }
    DrawNotice("##coop_join_problem", ImVec4(1.0f, 0.55f, 0.45f, 1.0f), JoinProblemTitle(), why,
               "The connection is fine -- this is only about loading the campaign.");
}

// A guest not following the host's Hamlet screen (hamlet_mirror.h): the guest is
// told why, the host who.
void DrawHamletScreenBanner() {
    if (const char* differs = HamletDiffersNotice()) {
        DrawNotice("##coop_hamlet_differs", ImVec4(0.75f, 0.85f, 1.0f, 1.0f),
                   "YOUR HAMLET VIEW DIFFERS FROM THE HOST'S", differs,
                   "To correct it now: open the panel (F9), Sync, FIX DESYNC.");
    }
    const char* why = HamletScreenNotice();
    if (!why || !why[0]) return;
    DrawNotice("##coop_hamlet_screen", ImVec4(1.0f, 0.85f, 0.35f, 1.0f),
               CurrentRole() == Role::Host ? "A PLAYER IS NOT FOLLOWING YOU"
                                           : "NOT FOLLOWING THE HOST",
               why, "Nothing is lost: the Hamlet is checked against the host's saves.");
}

// The password was not the host's (net_auth.h): said on screen, panel open or not.
void DrawPasswordBanner() {
    const char* why = NetAuthError();
    if (CurrentRole() != Role::Guest || !why || !why[0]) return;
    DrawNotice("##coop_password", ImVec4(1.0f, 0.55f, 0.45f, 1.0f), 
               NetNoFreePlace() ? "NO FREE PLACE: NOT CONNECTED" : "WRONG PASSWORD: NOT CONNECTED", why,
               NetNoFreePlace() ? "Then open the panel (F9), Connection, and press Join."
                                : "Open the panel (F9), Connection: type the host's password and press Join.");
}

void DrawVersionBanner() {
    char why[240] = {};
    if (!PeerVersionMismatch(why, sizeof(why))) return;
    DrawNotice("##coop_version", ImVec4(1.0f, 0.55f, 0.45f, 1.0f),
               "VERSION MISMATCH: NOT CONNECTED", why,
               "Update both games to the same DD Co-op release, then connect again.");
    char newer[24] = {};
    if (NewerVersionOut(newer, sizeof(newer))) {
        // The notice takes no clicks; the panel has the button.
        ImGui::Begin("##coop_version");
        ImGui::TextDisabled("DD Co-op %s is out -- the co-op panel (F9) has the download.", newer);
        ImGui::End();
    }
}

void DrawStatusPanel() {
    ImGui::SetNextWindowSize(ImVec2(310, 0), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(12, 12), ImGuiCond_FirstUseEver);
    // Starts FOLDED to its title bar at the top left; the player clicks it open.
    // Nothing ever unfolds it by itself (2026-12-07: it "keeps popping out
    // in the middle of the fight and blocking half the screen").
    ImGui::SetNextWindowCollapsed(true, ImGuiCond_Once);
    // A newer version is said in the title too: the panel is usually folded.
    char newer[24] = {};
    const bool update = NewerVersionOut(newer, sizeof(newer));
    char title[96] = {};
    sprintf_s(title, "DD Co-op " DDCOOP_VERSION "%s###DDCoop", update ? " - update available" : "");
    if (!ImGui::Begin(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::End();
        return;
    }
    if (update) {
        ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.35f, 1.0f),
                           "DD Co-op %s is out. Every player needs the same version.", newer);
        if (ImGui::Button("Get it (Nexus Mods)", ImVec2(220, 0))) OpenDownloadPage();
        ImGui::Separator();
    }

    const Role role = CurrentRole();
    const bool connected = NetPeerConnected();

    // AUTO-BATTLE: the one switch a player needs to leave the game running.
    {
        bool on = AutoBattleOn();
        const char* what = role == Role::Guest ? "Auto-battle: the game plays your monsters (F8)"
                                               : "Auto-battle: the heroes play themselves (F8)";
        if (ImGui::Checkbox(what, &on) && on != AutoBattleOn()) ToggleAutoBattle();
    }

    // Status stays OUTSIDE the collapsers: it is the one line worth seeing even
    // when everything else is folded away.
    ImGui::Text("%s", RoleName(role));
    ImGui::SameLine();
    if (connected) {
        ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f), "- connected");
    } else if (role == Role::None) {
        ImGui::TextDisabled("- single player");
    } else {
        ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "- waiting for peer");
    }

    // PING METER: the round trip to each machine this one plays with, so a slow
    // connection can be seen rather than guessed at. Under 70 ms good, up to
    // 100 ms fair, above that poor. It is only shown -- nothing decides by it.
    if (connected) {
        auto ping_line = [](const char* who, int ms) {
            ImGui::Text("  Ping %s:", who);
            ImGui::SameLine();
            if (ms < 0) {
                ImGui::TextDisabled("measuring...");
            } else if (ms < 70) {
                ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f), "%d ms (good)", ms);
            } else if (ms <= 100) {
                ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.35f, 1.0f), "%d ms (fair)", ms);
            } else {
                ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "%d ms (poor)", ms);
            }
        };
        if (role == Role::Host) {
            for (uint8_t pl = 1; pl < kMaxPlayers; ++pl) {
                if (!NetPlayerConnected(pl)) continue;
                ping_line(DisplayName(pl), NetPingMs(pl));
            }
        } else {
            ping_line(DisplayName(0), NetPingMs(0));
        }
    }

    // WHERE THE HOST IS.
    //
    // Kept outside the collapsers, next to the connection line, because this is
    // the guest's whole view of the game while the host is doing housekeeping.
    // The guest plays no campaign -- it has no estate, roster or quest -- so
    // without this it has no way of knowing whether the host is picking quests,
    // buying provisions, or already fighting.
    //
    // It is REPORTED, not obeyed. The guest is told where the host is; nothing
    // here moves the guest. Putting the guest into the Hamlet would only show it
    // an empty town, and the one case where it genuinely should move -- the host
    // entering a battle -- is worth building deliberately.
    if (role == Role::Guest) {
        GameStateMsg peer{};
        if (PeerGameState(&peer)) {
            ImGui::Separator();
            ImGui::Text("Host:");
            ImGui::SameLine();
            if (peer.in_battle) {
                ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.4f, 1.0f), "IN A BATTLE");
            } else {
                ImGui::TextColored(ImVec4(0.7f, 0.85f, 1.0f, 1.0f), "%s",
                                   GameStateInWords(peer.state));
            }
        } else if (connected) {
            ImGui::Separator();
            ImGui::TextDisabled("Host: waiting for its first report");
        }

        // MODS, NAMED, WHEN THEY DISAGREE.
        //
        // A missing mod does not announce itself. Actor ids and skill ids are
        // exactly what mods add and renumber, and they are exactly what the wire
        // protocol keys on -- so a guest without the host's mods resolves the
        // same id to different content and plays a fight that is wrong rather
        // than obviously broken. Silence would be the worst possible report, so
        // the ids are listed rather than summarised.
        if (PeerModsKnown()) {
            char missing[kMaxMods][kModIdLen] = {};
            char titles[kMaxMods][kModNameLen] = {};
            const int n = ModMismatch(missing, titles, kMaxMods);
            ImGui::Separator();
            if (n == 0) {
                ImGui::TextColored(ImVec4(0.6f, 0.9f, 0.6f, 1.0f),
                                   "Mods: %d required, all present", PeerModCount());
            } else {
                ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "MOD MISMATCH");
                ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.5f, 1.0f),
                                   "%d of %d required mod(s) missing here:", n,
                                   PeerModCount());
                for (int i = 0; i < n; ++i) {
                    // Title first, id second. The title is what identifies the
                    // mod to a person; the id is what the Workshop URL needs,
                    // so both earn their place -- but a bare number would leave
                    // the player with nothing to search for.
                    if (titles[i][0]) {
                        ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.6f, 1.0f), "   %s",
                                           titles[i]);
                        ImGui::SameLine();
                        ImGui::TextDisabled("(%s)", missing[i]);
                    } else {
                        ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.6f, 1.0f), "   %s",
                                           missing[i]);
                        ImGui::SameLine();
                        ImGui::TextDisabled("(name unknown)");
                    }
                }
                ImGui::TextDisabled("subscribe to these, then relaunch");
            }
        }

        // WATCHING THE FIGHT THE GUEST IS NOT IN.
        //
        // The host already sends a snapshot after every decision -- it exists so
        // the two machines can be compared. It happens to be the only live
        // picture the guest has of a battle it has not joined, so it is drawn
        // here as well as diffed.
        //
        // This is what makes the waiting bearable. Without it the guest gets a
        // label that changes every few minutes; with it, the player can see the
        // fight actually happening -- who is in it, and who is losing.
        // Drawn in town as well as in a fight.
        //
        // The same message carries both: during a raid it is the battle, and in
        // town it is the party as the host left it. Gating on in_battle meant
        // the town report -- the whole point of which is the stretch where the
        // guest has nothing to look at -- was never drawn.
        SnapshotMsg snap{};
        // In its own folded section: drawn open, this table
        // appeared the moment a fight began and the self-sizing panel spread over
        // half the screen in the middle of the fight.
        if (LastPeerSnapshot(&snap) && snap.count > 0 &&
            ImGui::CollapsingHeader(peer.in_battle ? "Host's battle###hostbattlehdr"
                                                   : "Host's party###hostbattlehdr")) {
            if (ImGui::BeginTable("hostbattle", 3,
                                  ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("who");
                ImGui::TableSetupColumn("rank");
                ImGui::TableSetupColumn("hp");
                ImGui::TableHeadersRow();
                for (int i = 0; i < snap.count && i < kMaxSnapshotActors; ++i) {
                    const SnapshotActor& a = snap.actors[i];
                    float hp = 0.0f;
                    memcpy(&hp, &a.hp_bits, sizeof(hp));

                    // Rank masks are one bit per rank; show the position, not
                    // the mask, because the mask means nothing to a reader.
                    int rank = 0;
                    for (int b = 0; b < 4; ++b) {
                        if (a.rank_mask & (1u << b)) { rank = b + 1; break; }
                    }

                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    if (a.is_hero) {
                        ImGui::TextColored(ImVec4(0.75f, 0.85f, 1.0f, 1.0f), "%s", a.name);
                    } else {
                        ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.5f, 1.0f), "%s", a.name);
                    }
                    ImGui::TableNextColumn();
                    if (rank) ImGui::Text("%d", rank); else ImGui::TextDisabled("-");
                    // a blank rank in town is correct, not missing data
                    ImGui::TableNextColumn();
                    // A dead or dying actor is the thing worth noticing.
                    // A hero at 0 is on death's door and still fighting; only a
                    // monster at 0 is a corpse.
                    if (hp <= 0.0f) {
                        ImGui::TextColored(ImVec4(1.0f, 0.35f, 0.35f, 1.0f), "%s",
                                           a.is_hero ? "death's door" : "dead");
                    } else {
                        ImGui::Text("%.0f", hp);
                    }
                }
                ImGui::EndTable();
            }
            if (peer.in_battle) {
                ImGui::TextDisabled("host's battle, decision %u", snap.seq);
            } else {
                ImGui::TextDisabled("host's party (in town)");
            }
        }
    }

    if (CurrentRole() != Role::None && ImGui::CollapsingHeader("Teams")) {
        TeamsPanel();
        if (CurrentRole() == Role::Host) {
            bool camp = GuestsMayCamp();
            if (ImGui::Checkbox("Players use their own heroes' camping skills", &camp)) SetGuestsMayCamp(camp);
            bool props = GuestsMayUseProps();
            if (ImGui::Checkbox("Players use curios and disarm traps with their own heroes", &props)) SetGuestsMayUseProps(props);
        }
    }

    // DISPLAY NAME : once this game hosts or joins. Shown
    // to everyone on the cursor dots, the Teams buttons and the ping lines; blank
    // keeps "Host" / "Player N". Never written to the log.
    if (CurrentRole() != Role::None &&
        ImGui::CollapsingHeader("Display name")) {
        static char name[kPlayerNameLen] = {};
        static bool seeded = false;
        if (!seeded) {
            seeded = true;
            strncpy_s(name, MyChosenName(), _TRUNCATE);
        }
        if (ImGui::InputTextWithHint("##display_name", "the name the other players see", name,
                                     17)) {
            SetMyName(name);
        }
        ImGui::SameLine();
        ImGui::TextDisabled(MyChosenName()[0] ? "" : "(blank: %s)", PlayerName(MyPlayer()));
    }

    if (ImGui::CollapsingHeader("Connection")) {
        ConnectionPanel(connected);
    }

    if (ImGui::CollapsingHeader("Co-op saves")) {
        CoopSavesPanel();
    }

    if (ImGui::CollapsingHeader("Battle")) {
        ImGui::Text("Turn: %s", TurnOwnerText());
        // TURN ALERTS (hero_say.h): when it is this player's turn.
        bool bark = TurnBarkOn();
        if (ImGui::Checkbox("My hero says \"Your turn!\"", &bark)) SetTurnBark(bark);
        bool flash = TurnFlashOn();
        if (ImGui::Checkbox("Flash the taskbar on my turn", &flash)) SetTurnFlash(flash);
        ImGui::Text("Gate timeouts: %lu", GateTimeouts());
        ImGui::BeginDisabled(true);
        ImGui::Button("PASS TURN TO PARTNER", ImVec2(220, 0));
        ImGui::EndDisabled();
    }

    if (ImGui::CollapsingHeader("Sync")) {
        const unsigned long checked = SnapshotsChecked();
        const unsigned long bad = SnapshotMismatches();
        ImGui::Text("Decisions checked: %lu", checked);
        if (bad > 0) {
            ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f),
                               "DESYNC: %lu mismatch(es)", bad);
        } else if (checked > 0) {
            ImGui::TextColored(ImVec4(0.4f, 1.0f, 0.4f, 1.0f), "in sync");
        } else {
            ImGui::TextDisabled("nothing checked yet");
        }
        // The cure that works: reload the campaign on the guest. Either side
        // may press it; the host sends its save and the guest rejoins.
        ImGui::BeginDisabled(!NetPeerConnected() || CurrentRole() == Role::None);
        if (ImGui::Button("FIX DESYNC", ImVec2(150, 0))) {
            if (CurrentRole() == Role::Host) ResyncNow("the host pressed FIX DESYNC");
            else SendResyncRequest();
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("guest reloads the host's save now; the host waits for it");
        if (ResyncDeferred()) {
            ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.35f, 1.0f),
                               "FIX DESYNC queued: runs when this fight ends");
        }
    }

    // A desync is worth seeing even with Sync folded away -- it is the one thing
    // that makes everything on screen untrustworthy.
    if (SnapshotMismatches() > 0) {
        ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "!! DESYNC (%lu)",
                           SnapshotMismatches());
    }

    // Players hit bugs we cannot reproduce, and finding the logs to send was the
    // step nobody took. One click puts everything in one zip.
    if (CurrentRole() != Role::None) {
        bool share = LogSharingOn();
        if (ImGui::Checkbox("Share my co-op log with the players in this session", &share)) SetLogSharing(share);
        ImGui::TextDisabled("One bug report then covers everyone. Passwords, invite codes,\n"
                            "IP addresses, Windows and PC names are masked first. It goes\n"
                            "only to these players' games, not to a website or to us.");
    }
    static char report[MAX_PATH] = "";
    static bool report_ok = false;
    if (ImGui::Button("Save a bug report", ImVec2(150, 0))) report_ok = SaveBugReport(report, sizeof(report));
    if (report[0]) {
        if (report_ok) {
            ImGui::SameLine();
            if (ImGui::SmallButton("Show it")) ShowBugReport(report);
            ImGui::TextWrapped("Saved %s -- attach it to your post on the Nexus page "
                               "(IP addresses and your Windows name are masked).", report);
        } else {
            ImGui::TextColored(ImVec4(1.0f, 0.3f, 0.3f, 1.0f), "Bug report not saved: %s", report);
        }
    }

    ImGui::TextDisabled("F9 hides these panels");
    ImGui::End();
}

// Rank from a rank mask: bit N means rank N+1, so the lowest set bit is the
// rank the actor stands in. -1 when the mask is empty.
// Where the skill bar sits, in window pixels: x from the left, y up from the
// bottom. Tunable because it has to sit beside the engine's panel, and that
// panel's own position is itself a setting.
int g_skillbar_x = 470;
int g_skillbar_y = 40;

int OverlaySkillBarX() { return g_skillbar_x; }
int OverlaySkillBarY() { return g_skillbar_y; }

// Written straight back to ddcoop.ini, so a drag survives the next launch and
// nobody has to fight a battle to check a number.
void SaveOverlaySkillBar(int x, int y) {
    g_skillbar_x = x;
    g_skillbar_y = y;
    char ini[MAX_PATH];
    GetModuleFileNameA(nullptr, ini, sizeof(ini));
    char* slash = strrchr(ini, '\\');
    if (!slash) return;
    slash[1] = 0;
    strncat_s(ini, sizeof(ini), "ddcoop.ini", _TRUNCATE);
    char v[16];
    sprintf_s(v, sizeof(v), "%d", x);
    WritePrivateProfileStringA("ui", "skillbar_x", v, ini);
    sprintf_s(v, sizeof(v), "%d", y);
    WritePrivateProfileStringA("ui", "skillbar_y", v, ini);
    Logf("skill bar: moved to x=%d, y=%d (saved)", x, y);
}

int RankFromMaskPublic(unsigned mask) {
    for (int i = 0; i < 8; ++i) {
        if (mask & (1u << i)) return i;
    }
    return -1;
}


} // namespace

void InstallOverlay(int enabled) {
    g_enabled = (enabled != 0);
}

bool OverlayVisible() { return g_visible; }
void SetOverlaySkillBar(int x, int y) { g_skillbar_x = x; g_skillbar_y = y; }

void OverlayToggle() { g_visible = !g_visible; }

bool AutoBattleOn() {
    return IControlMonsters() ? MonsterAutoBattle() : HeroAiEnabled();
}

void ToggleAutoBattle() {
    if (IControlMonsters()) {
        if (!MonsterControlEnabled()) {
            Logf("auto-battle: not available -- monster control is off on this side");
            return;
        }
        SetMonsterAutoBattle(!MonsterAutoBattle());
        return;
    }
    if (!HeroAiAvailable()) {
        Logf("auto-battle: not available -- the hero AI could not be verified against "
             "this game build");
        return;
    }
    SetHeroAiActive(!HeroAiEnabled());
}

bool OverlayHandleEvent(const void* sdl_event) {
    if (!g_enabled || !g_inited || !sdl_event) return false;

    ImGui_ImplSDL2_ProcessEvent(static_cast<const SDL_Event*>(sdl_event));

    // Only claim an event the panel is actually using. Claiming everything would
    // make the game unplayable whenever the panel happened to be open.
    const ImGuiIO& io = ImGui::GetIO();
    const SDL_Event* e = static_cast<const SDL_Event*>(sdl_event);
    // The first few clicks, with where the panel believes the mouse is: a click
    // that misses the panel is a coordinate disagreement, and this names it.
    static int clicks_logged = 0;
    if (e->type == SDL_MOUSEBUTTONDOWN && clicks_logged < 5) {
        ++clicks_logged;
        LogV("overlay: click at (%d,%d); the panel's mouse is at (%.0f,%.0f) and it %s the click",
             e->button.x, e->button.y, io.MousePos.x, io.MousePos.y,
             (g_visible && io.WantCaptureMouse) ? "takes" : "leaves");
    }
    switch (e->type) {
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
    case SDL_MOUSEWHEEL:
    case SDL_MOUSEMOTION:
        return (g_visible || g_share_ask_up || MonsterCommandPanelWantsMouse()) && io.WantCaptureMouse;
    case SDL_KEYDOWN:
    case SDL_KEYUP:
    case SDL_TEXTINPUT:
        return g_visible && io.WantCaptureKeyboard;
    default:
        return false;
    }
}

// Called from the SDL_GL_SwapWindow hook, once per frame, with the GL context
// current and the game's own drawing finished.
void OverlayRender(::SDL_Window* window) {
    if (!g_enabled || !window) return;

    if (!g_inited) {
        // Initialise against the game's OWN window and context rather than
        // creating any of our own -- the overlay is a passenger on its frame.
        if (!ImGui::CreateContext()) return;
        ImGuiIO& io = ImGui::GetIO();
        io.IniFilename = nullptr;          // do not litter the game directory
        ImGui::StyleColorsDark();
        MonsterPanelInitFonts();

        SDL_GLContext ctx = SDL_GL_GetCurrentContext();
        if (!ImGui_ImplSDL2_InitForOpenGL(window, ctx) ||
            !ImGui_ImplOpenGL3_Init("#version 130")) {
            Logf("overlay: ImGui init failed");
            g_enabled = false;
            return;
        }
        g_window = window;
        g_inited = true;
        Logf("overlay ON  (ImGui on the game's GL context; F9 toggles)");
        {
            // DEVELOPER ONLY ([diag] panel_hidden=1): start with the panels hidden,
            // for pictures of the game itself.
            char ini[MAX_PATH] = {};
            GetModuleFileNameA(nullptr, ini, sizeof(ini));
            char* slash = strrchr(ini, '\\');
            if (slash) slash[1] = 0;
            strcat_s(ini, "ddcoop.ini");
            if (DdcIniInt("diag", "panel_hidden", 0, ini)) g_visible = false;
        }
        int ww = 0, wh = 0, dw = 0, dh = 0, wx = 0, wy = 0;
        SDL_GetWindowSize(window, &ww, &wh);
        SDL_GL_GetDrawableSize(window, &dw, &dh);
        SDL_GetWindowPosition(window, &wx, &wy);
        const Uint32 fl = SDL_GetWindowFlags(window);
        Logf("overlay: window %dx%d at (%d,%d), drawable %dx%d, %s", ww, wh, wx, wy, dw, dh,
             (fl & SDL_WINDOW_FULLSCREEN_DESKTOP) == SDL_WINDOW_FULLSCREEN_DESKTOP
                 ? "fullscreen (desktop)"
                 : (fl & SDL_WINDOW_FULLSCREEN) ? "fullscreen (exclusive)" : "windowed");
    }

    ImGui_ImplOpenGL3_NewFrame();
    ImGui_ImplSDL2_NewFrame();
    ImGui::NewFrame();
    if (!GameBuildSupported()) {
        // Nothing else: every other panel reads game memory at this build's
        // addresses.
        DrawUnsupportedBuild();
    } else {
        if (g_visible) {
            DrawStatusPanel();
        }
        // Drawn even when the main panel is hidden: it is a question the player
        // has to answer for the game to continue, not a readout they might toggle
        // away.
        DrawBarrierBanner();
        DrawSaveProblemBanner();
        PollTestPanelRole();
        if (AutoBattleOn()) {
            // Always visible, even with F9 hiding the panels: a game playing
            // itself must never be mistaken for a game that ignores the mouse.
            const ImGuiViewport* vp = ImGui::GetMainViewport();
            const char* msg = "AUTO-BATTLE ON  -  press F8 to take over";
            const ImVec2 sz = ImGui::CalcTextSize(msg);
            ImDrawList* fg = ImGui::GetForegroundDrawList();
            const ImVec2 at(vp->Pos.x + (vp->Size.x - sz.x) * 0.5f, vp->Pos.y + 118.0f);
            fg->AddRectFilled(ImVec2(at.x - 10, at.y - 5), ImVec2(at.x + sz.x + 10, at.y + sz.y + 5),
                              IM_COL32(60, 12, 8, 220), 3.0f);
            fg->AddText(at, IM_COL32(240, 200, 120, 255), msg);
        }
    DrawGuestLoadBanner();
        DrawVersionBanner();
        DrawShareQuestion();
        DrawPasswordBanner();
        DrawJoinProblemBanner();
        DrawStallBanner();
        DrawOwnerLabels();
        DrawHamletCursors();
        HamletCheckFrame();
        DrawHamletScreenBanner();
        DrawMonsterCommandPanel();
        DrawMonsterPrompt();
    }
    ImGui::Render();
    ImDrawData* dd = ImGui::GetDrawData();
    ImGui_ImplOpenGL3_RenderDrawData(dd);
    ++g_frames;

    // After everything, so a picture shows what the player would see: the
    // game's frame with our panels on top of it.
    {
        int dw = 0, dh = 0;
        SDL_GL_GetDrawableSize(window, &dw, &dh);
        CaptureIfRequested(dw, dh);
    }
    PollRemoteInput();

    // Diagnostic: says whether ImGui produced any geometry at all, which
    // separates "the panel was never drawn" from "it was drawn somewhere
    // invisible" -- two very different problems with the same symptom.
    // The first three reports settle whether the overlay draws; after that,
    // once an hour at 60 fps, so a long session does not fill the log.
    static unsigned long last_report = 0;
    static int reports = 0;
    const unsigned long every = reports < 3 ? 240ul : 216000ul;
    if (g_frames - last_report >= every) {
        last_report = g_frames;
        ++reports;
        const MonsterPrompt& p = CurrentMonsterPrompt();
        LogV("overlay: frame %lu  verts=%d  cmdlists=%d  promptActive=%d  visible=%d",
             g_frames, dd ? dd->TotalVtxCount : -1, dd ? dd->CmdListsCount : -1,
             p.active ? 1 : 0, g_visible ? 1 : 0);
    }
}

} // namespace ddc
