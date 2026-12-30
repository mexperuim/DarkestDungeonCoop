#pragma once

namespace ddc {

// Prefixes the game window title with [HOST] or [GUEST] and places the two
// side by side, so a tester can tell the instances apart. No-op when
// DD_COOP_ROLE is unset, so a normal single-player session is untouched.
//
// Must be installed from DllMain: SDL_CreateWindow is called early, and a title
// fixed up afterwards would race the game setting its own.
void InstallWindowLabel();

// Shows a line of text in the title bar, after the [HOST]/[GUEST] tag. Passing
// null restores the plain title.
//
// The game has no UI the mod can draw into, and a prompt written only to the log
// is invisible while playing -- a turn waiting for input simply looks like the
// game has frozen. The title bar is the one surface always on screen that costs
// nothing to write to.
void SetWindowPrompt(const char* text);

// Draw and present ONE frame from outside the game's loop.
//
// The overlay normally rides on SDL_GL_SwapWindow, which the game calls once a
// frame. But the monster prompt blocks the game's thread waiting for an answer,
// so the game never reaches SwapWindow and the panel that is asking the question
// never appears. A blocking wait has to drive its own frames or it cannot show
// anything at all.
//
// Safe because the game is paused: nothing else is touching the GL context.
void PumpOverlayFrame();

// The game window's client size, and the cursor position within it. Used to work
// out which hero rank the player is pointing at while a turn is paused.
bool GetWindowMetrics(int* client_w, int* client_h);
// The game's own (SDL) window, or null before it exists. HWND as void*: this
// header is included where windows.h is not.
void* GameWindowHandle();
bool GetCursorInWindow(int* x, int* y);

// The game's own layout frame. Every screen is laid out in 1920x1080 units
// (campaign/town/town.layout.darkest, scripts/layout/*) and drawn scaled to fit
// the window and centred: black bands above and below on a narrower window
// (4:3), left and right on a wider one (21:9). Measured 2026-10-23 on 960x720,
// 1280x720 and 1680x720 windows in the Hamlet. A point given in these units
// names the same thing on every window shape, which a fraction of the window
// does not. Points in the bands fall outside 0..1920 / 0..1080.
constexpr float kLayoutW = 1920.0f, kLayoutH = 1080.0f;
void WindowToLayout(float x, float y, int w, int h, float* lx, float* ly);
void LayoutToWindow(float lx, float ly, int w, int h, float* x, float* y);

} // namespace ddc
