// window_label.cpp -- put the role in the window title.
//
// Two instances of the same game, same size, same content, are indistinguishable
// on screen. That is not cosmetic during testing: "click only on the guest" is
// not an instruction anyone can follow against two identical windows, and a test
// whose result depends on which window was clicked is worthless if that cannot be
// known afterwards. One run was already spent on clicks that probably landed on
// the wrong instance.
//
// SDL_CreateWindow takes the title as its first argument, so the title is
// rewritten on the way through rather than fixed up afterwards -- no race with
// the game setting its own title, and it is correct from the first frame.

#include "crashinfo.h"
#include "window_label.h"

#include <windows.h>
#include <cstdio>
#include <cstring>

#include "iat.h"
#include "log.h"
#include "net.h"
#include "overlay.h"

namespace ddc {
namespace {

// SDL_Window* SDL_CreateWindow(const char* title, int x, int y, int w, int h,
//                              Uint32 flags);
using CreateWindowFn = void* (*)(const char*, int, int, int, int, unsigned);

CreateWindowFn g_original = nullptr;
char g_title[256] = {};

void* HookCreateWindowImpl(const char* title, int x, int y, int w, int h, unsigned flags) {
    const Role role = CurrentRole();
    if (role == Role::None) {
        return g_original(title, x, y, w, h, flags);   // untouched in single player
    }

    snprintf(g_title, sizeof(g_title), "[%s]  %s", RoleName(role),
             (title && !IsBadReadPtr(title, 1)) ? title : "Darkest Dungeon");

    // Side by side, so the two are not stacked on top of each other either. The
    // guest goes right of the host by its own width; if that runs off the screen
    // the window manager pulls it back, which is still better than exactly
    // overlapping.
    const int nx = (role == Role::Guest) ? w : 0;
    const int ny = 0;

    Logf("window: titled \"%s\" at (%d,%d)", g_title, nx, ny);
    return g_original(g_title, nx, ny, w, h, flags);
}

void* HookCreateWindow(const char* title, int x, int y, int w, int h, unsigned flags) {
    if (!g_original) return nullptr;
    void* made = HookCreateWindowImpl(title, x, y, w, h, flags);
    // The log window comes SECOND, after the game's (user, 2026-10-23).
    if (made) LogGameWindowReady();
    return made;
}

// SDL_GL_SwapWindow is the frame boundary: the game has finished drawing, the GL
// context is current, and the buffers have not been swapped yet. Drawing here
// puts the panel on top of the finished frame without touching how the game
// renders it.
using SwapWindowFn = void (*)(void*);
SwapWindowFn g_swap_original = nullptr;

// Remembered so a blocked wait can present frames of its own.
void* g_sdl_window = nullptr;

void KeepInBackground();

void HookSwapWindow(void* window) {
    g_sdl_window = window;
    KeepInBackground();
    CrashInfoOnGameThread();
    CrashTestFrame();
    CrashStep("mod: drawing its panels");
    OverlayRender(reinterpret_cast<SDL_Window*>(window));
    CrashStep("engine: presenting the frame");
    if (g_swap_original) g_swap_original(window);
    CrashStep("between frames (the engine drawing, input, sound)");
}

// Found by enumeration rather than FindWindow: the single-instance bypass
// deliberately makes FindWindow return null in the guest process, which is the
// very process that needs this.
//
// NOT THE LOG WINDOW (2026-10-23). The live log is a console, and a console
// counts as one of this process's visible top-level windows. When it was found
// first, the mod measured the console instead of the game: the host's Hamlet
// clicks were converted for the wrong size and the guest's game ignored them.
// Only the game's own (SDL) window is taken.
HWND g_hwnd = nullptr;

BOOL CALLBACK FindOurWindow(HWND h, LPARAM) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (h == GetConsoleWindow()) return TRUE;
    char cls[64] = {};
    GetClassNameA(h, cls, sizeof(cls));
    if (strcmp(cls, "SDL_app") != 0) return TRUE;
    if (pid == GetCurrentProcessId() && IsWindowVisible(h) && !GetWindow(h, GW_OWNER)) {
        g_hwnd = h;
        return FALSE;
    }
    return TRUE;
}

// DEVELOPER TEST ONLY ([diag] background_window=1, set by the test harness): keep this
// game's windows out of the way of the person at the PC -- the game window BEHIND every
// other window, never activated; the log console minimized.
// NOT minimized and NOT off-screen (2026-12-08): a game whose window is not on any
// screen -- minimized, or moved past the screen's edge -- blocks inside the graphics
// driver once the fight UI draws (glMapBufferRange under 0x72DAA1) and its turn never
// comes; every game froze at the fight's first turn both ways. A window that is merely
// covered keeps drawing. So a minimized test window is restored, at the bottom.
void KeepInBackground() {
    static int on = -1;
    static DWORD last = 0;
    if (on < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        on = GetPrivateProfileIntA("diag", "background_window", 0, ini) > 0 ? 1 : 0;
        if (on) Logf("window: DEVELOPER TEST -- this game runs behind every other window, without focus");
    }
    const DWORD now = GetTickCount();
    if (!on || now - last < 1000) return;
    last = now;
    if (!g_hwnd) EnumWindows(&FindOurWindow, 0);
    if (!g_hwnd) return;
    if (IsIconic(g_hwnd)) ShowWindow(g_hwnd, SW_SHOWNOACTIVATE);
    RECT r{};
    GetWindowRect(g_hwnd, &r);
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    if (r.right <= vx) {   // left off-screen by an older build: back on the screen
        SetWindowPos(g_hwnd, HWND_BOTTOM, vx + 40, 40, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
    } else {
        SetWindowPos(g_hwnd, HWND_BOTTOM, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }
    const HWND con = GetConsoleWindow();
    if (con && IsWindowVisible(con) && !IsIconic(con)) ShowWindow(con, SW_SHOWMINNOACTIVE);
}

} // namespace

void SetWindowPrompt(const char* text) {
    if (!g_hwnd) EnumWindows(&FindOurWindow, 0);
    if (!g_hwnd) return;
    char buf[320];
    if (text && text[0]) {
        snprintf(buf, sizeof(buf), "%s   %s", g_title[0] ? g_title : "Darkest Dungeon", text);
    } else {
        snprintf(buf, sizeof(buf), "%s", g_title[0] ? g_title : "Darkest Dungeon");
    }
    SetWindowTextA(g_hwnd, buf);
}

void PumpOverlayFrame() {
    // Nothing to present until the game has swapped at least once, which is also
    // how the window pointer is learned.
    if (!g_sdl_window || !g_swap_original) return;

    // Draw into BOTH buffers, and end on the one we started on.
    //
    // Presenting a single frame per pump made the screen flicker rather than
    // show the panel. With the game paused nothing redraws the scene, so each
    // swap put up the OTHER buffer -- holding a frame from a moment earlier --
    // and the display oscillated between two different pictures at pump rate.
    //
    // An even number of swaps returns to the buffer that was displayed before,
    // and drawing between each one leaves the overlay in both. The scene stops
    // oscillating and the panel becomes readable.
    OverlayRender(reinterpret_cast<SDL_Window*>(g_sdl_window));
    g_swap_original(g_sdl_window);
    OverlayRender(reinterpret_cast<SDL_Window*>(g_sdl_window));
    g_swap_original(g_sdl_window);
}

HWND GameWindow() {
    if (!g_hwnd) EnumWindows(&FindOurWindow, 0);
    return g_hwnd;
}

void* GameWindowHandle() { return GameWindow(); }

bool GetWindowMetrics(int* client_w, int* client_h) {
    if (!g_hwnd) EnumWindows(&FindOurWindow, 0);
    if (!g_hwnd) return false;
    RECT rc{};
    if (!GetClientRect(g_hwnd, &rc)) return false;
    if (client_w) *client_w = rc.right - rc.left;
    if (client_h) *client_h = rc.bottom - rc.top;
    return (rc.right > rc.left);
}

bool GetCursorInWindow(int* x, int* y) {
    if (!g_hwnd) EnumWindows(&FindOurWindow, 0);
    if (!g_hwnd) return false;
    POINT p{};
    if (!GetCursorPos(&p)) return false;
    if (!ScreenToClient(g_hwnd, &p)) return false;
    if (x) *x = p.x;
    if (y) *y = p.y;
    return true;
}

namespace {
void LayoutFrame(int w, int h, float* scale, float* ox, float* oy) {
    const float sx = w / kLayoutW, sy = h / kLayoutH;
    *scale = sx < sy ? sx : sy;
    *ox = (w - kLayoutW * *scale) * 0.5f;
    *oy = (h - kLayoutH * *scale) * 0.5f;
}
} // namespace

void WindowToLayout(float x, float y, int w, int h, float* lx, float* ly) {
    float s = 1.0f, ox = 0.0f, oy = 0.0f;
    LayoutFrame(w, h, &s, &ox, &oy);
    if (s <= 0.0f) s = 1.0f;
    *lx = (x - ox) / s;
    *ly = (y - oy) / s;
}

void LayoutToWindow(float lx, float ly, int w, int h, float* x, float* y) {
    float s = 1.0f, ox = 0.0f, oy = 0.0f;
    LayoutFrame(w, h, &s, &ox, &oy);
    *x = ox + lx * s;
    *y = oy + ly * s;
}

void InstallWindowLabel() {
    void* prev = PatchExeIat("SDL2.dll", "SDL_CreateWindow",
                             reinterpret_cast<void*>(&HookCreateWindow));
    if (!prev) return;      // nothing to say; the game just keeps its own title
    g_original = reinterpret_cast<CreateWindowFn>(prev);

    void* swap = PatchExeIat("SDL2.dll", "SDL_GL_SwapWindow",
                             reinterpret_cast<void*>(&HookSwapWindow));
    if (swap) g_swap_original = reinterpret_cast<SwapWindowFn>(swap);
}

} // namespace ddc
