// hamlet_cursors.cpp -- see hamlet_cursors.h.

#include "hamlet_cursors.h"

#include <windows.h>
#include <cstring>

#include "../../third_party/imgui/imgui.h"
#include "game_state.h"
#include "ini_gate.h"
#include "player_names.h"
#include "seats.h"
#include "window_label.h"

namespace ddc {
namespace {

// The Hamlet (19) and the town screens around it (18). DEVELOPER TEST ONLY
// ([diag] test_cursors_everywhere=1): everywhere, so a session that starts in a
// dungeon can check the dots; =2 also puts this player's cursor at a fixed spot
// of its own, since the harness has no mouse.
int g_everywhere = -1;

bool InHamlet() {
    int& everywhere = g_everywhere;
    if (everywhere < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        everywhere = static_cast<int>(DdcIniInt("diag", "test_cursors_everywhere", 0, ini));
    }
    const int s = CurrentGameState();
    return s == 18 || s == 19 || everywhere > 0;
}

struct Remote {
    bool visible = false;
    float x = 0.0f, y = 0.0f;   // fraction of the window
};
Remote g_remote[kMaxPlayers];

// Seat colours: host gold, then blue, green, violet, and for players 5-8
// orange, cyan, pink, white.
const ImU32 kColour[kMaxPlayers] = {
    IM_COL32(240, 190, 70, 255),
    IM_COL32(90, 170, 255, 255),
    IM_COL32(110, 220, 120, 255),
    IM_COL32(200, 130, 255, 255),
    IM_COL32(255, 140, 60, 255),
    IM_COL32(80, 220, 220, 255),
    IM_COL32(255, 120, 180, 255),
    IM_COL32(235, 235, 235, 255),
};

void SendOwn() {
    static bool shown = false;
    static uint16_t last_x = 0xFFFF, last_y = 0xFFFF;
    static DWORD last_sent = 0;
    if (CurrentRole() == Role::None || !NetPeerConnected()) {
        shown = false;
        return;
    }
    CursorMsg m{};
    m.player = MyPlayer();
    int w = 0, h = 0, cx = 0, cy = 0;
    bool here = InHamlet() && GetWindowMetrics(&w, &h) && w > 0 && h > 0 &&
                GetCursorInWindow(&cx, &cy) && cx >= 0 && cy >= 0 && cx < w && cy < h;
    if (InHamlet() && g_everywhere == 2) {
        here = true;
        w = h = 1;
        cx = cy = 0;
    }
    if (!here) {
        if (shown) {                        // say once that it has gone
            shown = false;
            m.visible = 0;
            SendCursor(m);
        }
        return;
    }
    m.visible = 1;
    // As a fraction of the game's layout frame, not of the window: a dot then
    // sits on the same building for a player whose window is another shape.
    float lx = 0.0f, ly = 0.0f;
    WindowToLayout(static_cast<float>(cx), static_cast<float>(cy), w, h, &lx, &ly);
    auto frac = [](float v, float size) {
        v /= size;
        if (v < 0.0f) v = 0.0f;
        if (v > 1.0f) v = 1.0f;
        return static_cast<uint16_t>(v * 65535.0f);
    };
    m.x = frac(lx, kLayoutW);
    m.y = frac(ly, kLayoutH);
    if (g_everywhere == 2) {
        m.x = static_cast<uint16_t>(65535.0 * (0.55 + 0.1 * m.player));
        m.y = static_cast<uint16_t>(65535.0 * 0.35);
    }
    const DWORD now = GetTickCount();
    // On a move at most ~10 times a second; standing still, again every 2 s, so a
    // player who joins later still gets a dot that does not move.
    const bool moved = m.x != last_x || m.y != last_y;
    if (shown && !moved && now - last_sent < 2000) return;
    if (shown && now - last_sent < 100) return;    // a rate, not a decision
    shown = true;
    last_x = m.x;
    last_y = m.y;
    last_sent = now;
    SendCursor(m);
}

} // namespace

void OnPeerCursor(const CursorMsg& m) {
    if (m.player >= kMaxPlayers || m.player == MyPlayer()) return;
    Remote& r = g_remote[m.player];
    r.visible = m.visible != 0;
    r.x = m.x / 65535.0f;
    r.y = m.y / 65535.0f;
}

void DrawHamletCursors() {
    SendOwn();
    if (!InHamlet()) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* fg = ImGui::GetForegroundDrawList();
    for (uint8_t p = 0; p < kMaxPlayers; ++p) {
        Remote& r = g_remote[p];
        if (!r.visible || p == MyPlayer()) continue;
        // A player who has left takes their dot with them.
        const bool there = CurrentRole() == Role::Host ? NetPlayerConnected(p) : NetPeerConnected();
        if (!there) {
            r.visible = false;
            continue;
        }
        float ax = 0.0f, ay = 0.0f;
        LayoutToWindow(r.x * kLayoutW, r.y * kLayoutH, static_cast<int>(vp->Size.x),
                       static_cast<int>(vp->Size.y), &ax, &ay);
        const ImVec2 at(vp->Pos.x + ax, vp->Pos.y + ay);
        fg->AddCircleFilled(at, 7.0f, IM_COL32(0, 0, 0, 160));
        fg->AddCircleFilled(at, 5.5f, kColour[p]);
        const char* name = DisplayName(p);
        const ImVec2 sz = ImGui::CalcTextSize(name);
        const ImVec2 tag(at.x + 10.0f, at.y - sz.y - 4.0f);
        fg->AddRectFilled(ImVec2(tag.x - 3, tag.y - 1), ImVec2(tag.x + sz.x + 3, tag.y + sz.y + 1),
                          IM_COL32(0, 0, 0, 170), 3.0f);
        fg->AddText(tag, kColour[p], name);
    }
}

} // namespace ddc
