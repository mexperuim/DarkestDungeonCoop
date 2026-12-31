// remote.cpp -- drive this game from a script.
//
// Testing this mod has always needed a person: two windows, a campaign to load,
// a dungeon to walk into, a fight to reach, and then a description of what the
// screen looked like. Every UI change cost a round trip. With screenshot.cpp for
// the looking and this for the doing, the whole loop can run unattended.
//
// HOW THE INPUT GETS IN, and why it is not the obvious way.
//
// The obvious way is PostMessage to the game's window, or SendInput at the
// desktop. Both were tried. SendInput types at whatever window is in front, and
// during a test two Darkest Dungeons are stacked on each other, so "in front" is
// the wrong one half the time. PostMessage was MEASURED not to work here: mouse
// messages posted to the SDL window, focused or not, moved nothing and clicked
// nothing -- the game does not take its mouse from the window message queue.
//
// What it does take is SDL_PollEvent, which the mod already owns (input_gate.cpp
// replaces it in the import table so the co-op hold can drop events). So a
// scripted click is handed to the game there, as an ordinary SDL event, ahead of
// the real queue. That is the same road assert_skip.cpp already uses to answer
// the boot assert with a synthetic ESC, and it is the last point before the game
// itself: if the game reads an event at all, it reads this one.
//
// windowID is COPIED FROM A REAL EVENT rather than invented. A synthetic event
// carrying window 0 is a plausible way to be quietly ignored, and the mod has no
// SDL handle of its own to ask.
//
// FILE-DRIVEN, one step per frame with a small gap, because a burst of clicks in
// one frame is not something any UI is written to survive.

#include "remote.h"
#include "dd_offsets.h"

#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <string>

#include "MinHook.h"
#include "log.h"
#include "net.h"

namespace ddc {
namespace {

// SDL event types and the field offsets we fill. Same values input_gate.cpp
// reads; kept here rather than shared so neither file can silently change the
// other's meaning.
constexpr unsigned kSdlKeyDown         = 0x300;
constexpr unsigned kSdlKeyUp           = 0x301;
constexpr unsigned kSdlMouseMotion     = 0x400;
constexpr unsigned kSdlMouseButtonDown = 0x401;
constexpr unsigned kSdlMouseButtonUp   = 0x402;
constexpr unsigned kSdlMouseWheel      = 0x403;
constexpr unsigned kSdlWindowEventType = 0x200;
constexpr size_t kWindowEventIdOffset  = 12;   // SDL_WindowEvent.event (Uint8)
constexpr unsigned char kSdlWindowEnter       = 10;   // SDL_WINDOWEVENT_ENTER
constexpr unsigned char kSdlWindowFocusGained = 12;   // SDL_WINDOWEVENT_FOCUS_GAINED

constexpr size_t kWindowIdOffset   = 8;    // every window event
constexpr size_t kKeyStateOffset   = 12;   // SDL_KeyboardEvent.state
constexpr size_t kKeyRepeatOffset  = 13;
constexpr size_t kKeyScanOffset    = 16;   // keysym.scancode
constexpr size_t kKeySymOffset     = 20;   // keysym.sym
constexpr size_t kMotionWhichOff   = 12;
constexpr size_t kMotionStateOff   = 16;
constexpr size_t kMotionXOffset    = 20;
constexpr size_t kMotionYOffset    = 24;
constexpr size_t kMotionXRelOffset = 28;
constexpr size_t kMotionYRelOffset = 32;
constexpr size_t kButtonWhichOff   = 12;
constexpr size_t kButtonOffset     = 16;
constexpr size_t kButtonStateOff   = 17;
constexpr size_t kButtonClicksOff  = 18;
constexpr size_t kButtonXOffset    = 20;
constexpr size_t kButtonYOffset    = 24;

constexpr unsigned char kSdlPressed  = 1;
constexpr unsigned char kSdlReleased = 0;
// SDL_Event is a union, 56 bytes on x64. See Compose().
constexpr size_t kSdlEventSize = 56;

constexpr unsigned char kButtonLeft  = 1;
constexpr unsigned char kButtonRight = 3;

struct Step {
    enum Kind { Move, Down, Up, RDown, RUp, KeyDown, KeyUp, Sleep, Enter, Focus,
                Travel, Door, Obstacle, Leave, Next, Wheel, Mark } kind;
    int a = 0;   // x, keysym, milliseconds, or (Travel) door slot / packed 4cc
    int b = 0;   // y
    // Mark: what to run. One per marker -- a single shared pointer ran a save
    // marker's argument through the screen check's function once both existed.
    void (*fn)(int) = nullptr;
    bool mirror = false;   // the host's Hamlet input (RemoteDropMirror may drop it)
    bool gated = false;    // "gclick": goes through the co-op input gate like a player's
    bool mirror_only = false;  // "mclick": sent to the guests, never given to this game
};
bool g_last_mirror = false;   // the event RemoteNextEvent last filled was the host's
bool g_last_gated = false;    // ...or a scripted click the gate judges (gclick)
bool g_last_mirror_only = false;   // ...or a host click this game itself ignores (mclick)

bool g_enabled = false;
char g_req[MAX_PATH]  = {};
char g_done[MAX_PATH] = {};
std::deque<Step> g_queue;
// What the mirror has pressed and not yet released, so a drop can let go of it.
bool g_mirror_left = false, g_mirror_right = false;
int g_mirror_key = 0;
int g_mirror_last_x = -1, g_mirror_last_y = -1;
unsigned long g_mirror_delivered = 0;
DWORD g_next_due = 0;
DWORD g_last_poll = 0;
int g_mouse_x = 640, g_mouse_y = 360;
unsigned g_window_id = 0;
unsigned long g_batches = 0;
unsigned long g_sent = 0;
unsigned long g_asks = 0;      // how often the game asked us for an event
DWORD g_stuck_report = 0;
bool g_finishing = false;

void PathBesideExe(const char* leaf, char* out, size_t n) {
    char path[MAX_PATH];
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    char* slash = strrchr(path, '\\');
    if (slash) slash[1] = '\0';
    strncpy_s(out, n, path, _TRUNCATE);
    strncat_s(out, n, leaf, _TRUNCATE);
}

// SDL keysyms. Printable keys are their own ASCII; the rest carry
// SDLK_SCANCODE_MASK over the scancode.
constexpr int kScancodeMask = 1 << 30;

int KeySym(const std::string& name) {
    if (name.size() == 1) {
        const char c = name[0];
        if (c >= 'A' && c <= 'Z') return c - 'A' + 'a';
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) return c;
    }
    if (name == "escape" || name == "esc") return 27;
    if (name == "space")   return 32;
    if (name == "return" || name == "enter") return 13;
    if (name == "tab")     return 9;
    if (name == "backspace") return 8;
    if (name == "up")      return kScancodeMask | 82;
    if (name == "down")    return kScancodeMask | 81;
    if (name == "right")   return kScancodeMask | 79;
    if (name == "left")    return kScancodeMask | 80;
    if (name.size() >= 2 && name[0] == 'f') {
        const int n = atoi(name.c_str() + 1);
        if (n >= 1 && n <= 12) return kScancodeMask | (58 + n - 1);   // SDL_SCANCODE_F1 = 58
    }
    return 0;
}

// The scancode SDL would have put next to that keysym. Filled in because a game
// is as likely to read one as the other.
int ScanFor(int sym) {
    if (sym & kScancodeMask) return sym & ~kScancodeMask;
    if (sym >= 'a' && sym <= 'z') return 4 + (sym - 'a');            // SDL_SCANCODE_A = 4
    if (sym >= '1' && sym <= '9') return 30 + (sym - '1');           // SDL_SCANCODE_1 = 30
    if (sym == '0')  return 39;
    if (sym == 13)   return 40;                                      // RETURN
    if (sym == 27)   return 41;                                      // ESCAPE
    if (sym == 8)    return 42;                                      // BACKSPACE
    if (sym == 9)    return 43;                                      // TAB
    if (sym == 32)   return 44;                                      // SPACE
    return 0;
}

void Enqueue(const std::string& line) {
    char verb[32] = {};
    int a = 0, b = 0;
    if (sscanf_s(line.c_str(), "%31s", verb, static_cast<unsigned>(sizeof(verb))) != 1) return;
    std::string v(verb);
    const char* rest = line.c_str() + v.size();

    if (v == "move" && sscanf_s(rest, "%d %d", &a, &b) == 2) {
        g_queue.push_back({Step::Move, a, b});
    } else if (v == "click" && sscanf_s(rest, "%d %d", &a, &b) == 2) {
        g_queue.push_back({Step::Move, a, b});
        g_queue.push_back({Step::Down, a, b});
        g_queue.push_back({Step::Up, a, b});
    } else if (v == "drag") {
        // "drag x1 y1 x2 y2": press, slide in eight steps, release -- the hallway
        // rank swap is a drag of one hero onto another.
        int c = 0, d = 0;
        if (sscanf_s(rest, "%d %d %d %d", &a, &b, &c, &d) != 4) return;
        g_queue.push_back({Step::Move, a, b});
        g_queue.push_back({Step::Down, a, b});
        for (int i = 1; i <= 8; ++i) {
            g_queue.push_back({Step::Move, a + (c - a) * i / 8, b + (d - b) * i / 8});
        }
        g_queue.push_back({Step::Up, c, d});
    } else if (v == "mclick" && sscanf_s(rest, "%d %d", &a, &b) == 2) {
        // A host click its own game IGNORES but the Hamlet mirror still sends
        // (2026-12-29): what a click on a dialog that is still opening looks like.
        g_queue.push_back({Step::Move, a, b});   // the hover both games need; harmless here
        g_queue.push_back({Step::Sleep, 300});
        Step d{Step::Down, a, b}; d.mirror_only = true; g_queue.push_back(d);
        Step u{Step::Up, a, b};   u.mirror_only = true; g_queue.push_back(u);
    } else if (v == "grclick" && sscanf_s(rest, "%d %d", &a, &b) == 2) {
        g_queue.push_back({Step::Move, a, b});    // gclick with the right button
        Step d{Step::RDown, a, b}; d.gated = true; g_queue.push_back(d);
        Step u{Step::RUp, a, b};   u.gated = true; g_queue.push_back(u);
    } else if (v == "save") {
        // The engine's own save, now: tests compare the games' files.
        Step m{Step::Mark, 0, 0};
        m.fn = [](int) { reinterpret_cast<void (*)()>(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)) + 0x60D610)(); };
        g_queue.push_back(m);
    } else if (v == "gclick" && sscanf_s(rest, "%d %d", &a, &b) == 2) {
        // A click the co-op input gate judges as a player's (2026-12-29): tests
        // of "why was my click ignored". Every other scripted input skips the gate.
        g_queue.push_back({Step::Move, a, b});
        Step d{Step::Down, a, b}; d.gated = true; g_queue.push_back(d);
        Step u{Step::Up, a, b};   u.gated = true; g_queue.push_back(u);
    } else if ((v == "down" || v == "up") && sscanf_s(rest, "%d %d", &a, &b) == 2) {
        // "down x y" / "up x y": the left button alone -- a quick drag is
        // down, one move, up (a player's flick, not drag's eight slides).
        g_queue.push_back({Step::Move, a, b});
        g_queue.push_back({v == "down" ? Step::Down : Step::Up, a, b});
    } else if (v == "rclick" && sscanf_s(rest, "%d %d", &a, &b) == 2) {
        g_queue.push_back({Step::Move, a, b});
        g_queue.push_back({Step::RDown, a, b});
        g_queue.push_back({Step::RUp, a, b});
    } else if (v == "key") {
        char name[32] = {};
        if (sscanf_s(rest, "%31s", name, static_cast<unsigned>(sizeof(name))) == 1) {
            const int sym = KeySym(name);
            if (!sym) {
                Logf("remote input: no key is called \"%s\" -- line skipped", name);
                return;
            }
            g_queue.push_back({Step::KeyDown, sym, 0});
            g_queue.push_back({Step::KeyUp, sym, 0});
        }
    } else if (v == "keydown" || v == "keyup") {
        // Held keys: walking the corridor is "keydown d", a sleep, "keyup d".
        char name[32] = {};
        if (sscanf_s(rest, "%31s", name, static_cast<unsigned>(sizeof(name))) == 1) {
            const int sym = KeySym(name);
            if (!sym) {
                Logf("remote input: no key is called \"%s\" -- line skipped", name);
                return;
            }
            g_queue.push_back({v == "keydown" ? Step::KeyDown : Step::KeyUp, sym, 0});
        }
    } else if (v == "sleep" && sscanf_s(rest, "%d", &a) == 1) {
        g_queue.push_back({Step::Sleep, a, 0});
    } else if (v == "travel") {
        // "travel" = the room's first open exit, "travel 2" = door slot 2 (0/2/4/6),
        // "travel coOP" = the exit into that corridor. See RouteStep().
        char arg[32] = {};
        int slot = -1;
        if (sscanf_s(rest, "%31s", arg, static_cast<unsigned>(sizeof(arg))) == 1) {
            if (strlen(arg) == 1 && arg[0] >= '0' && arg[0] <= '7') {
                slot = arg[0] - '0';
            } else if (strlen(arg) == 4) {
                memcpy(&slot, arg, 4);   // the engine's 4cc, byte for byte
                g_queue.push_back({Step::Travel, slot, 1});
                return;
            } else {
                Logf("remote input: \"travel %s\" -- expected a slot 0-7 or a 4-letter area name",
                     arg);
                return;
            }
        }
        g_queue.push_back({Step::Travel, slot, 0});
    } else if (v == "door") {
        g_queue.push_back({Step::Door, 0, 0});
    } else if (v == "obstacle") {
        g_queue.push_back({Step::Obstacle, 0, 0});
    } else if (v == "leave") {
        g_queue.push_back({Step::Leave, 0, 0});
    } else if (v == "next") {
        g_queue.push_back({Step::Next, 0, 0});
    } else {
        Logf("remote input: \"%s\" is not a command -- line skipped", line.c_str());
    }
}

// A press and its release want to be close together; everything else wants a
// couple of frames so the UI can react before the next click lands.
DWORD GapFor(Step::Kind kind) {
    switch (kind) {
    case Step::Move:
    case Step::Enter:
    case Step::Focus:   return 50;
    case Step::Down:
    case Step::RDown:
    case Step::KeyDown: return 70;
    default:            return 180;
    }
}

unsigned SdlTicks() {
    using Fn = unsigned (*)();
    static Fn fn = nullptr;
    if (!fn) {
        HMODULE sdl = GetModuleHandleA("SDL2.dll");
        if (sdl) fn = reinterpret_cast<Fn>(GetProcAddress(sdl, "SDL_GetTicks"));
    }
    return fn ? fn() : GetTickCount();
}

// THE GAME'S WINDOW, ASKED OF SDL when no real event has told us (2026-09-23).
//
// An unattended game that never gets focus, a mouse or a window event never
// learns its window id, and its scripted events went out as window 0. The game
// itself does not look at the id, so walking and map clicks still worked -- but
// ImGui's SDL backend drops events for a window it does not own, so the guest's
// monster panel never saw a single scripted click. SDL numbers windows from 1;
// the first id SDL_GetWindowFromID knows is the game's window.
unsigned SdlWindowId() {
    using Fn = void* (*)(unsigned);
    static Fn fn = nullptr;
    if (!fn) {
        HMODULE sdl = GetModuleHandleA("SDL2.dll");
        if (sdl) fn = reinterpret_cast<Fn>(GetProcAddress(sdl, "SDL_GetWindowFromID"));
    }
    if (!fn) return 0;
    for (unsigned id = 1; id <= 8; ++id) {
        if (fn(id)) return id;
    }
    return 0;
}

void Put32(void* ev, size_t off, int v) { memcpy(static_cast<char*>(ev) + off, &v, 4); }
void Put8(void* ev, size_t off, unsigned char v) { memcpy(static_cast<char*>(ev) + off, &v, 1); }

void Compose(void* ev, const Step& s) {
    // EXACTLY the size of SDL_Event, and not a byte more.
    //
    // This was 64 "to be safe", which killed the game on the very first
    // scripted click: SDL_Event is a 56-byte union on x64 (SDL_events.h --
    // padding[sizeof(void*) <= 8 ? 56 : ...]), the game hands us one on its
    // stack, and the extra eight bytes went straight through the return
    // address. Rounding a struct size up is not a safety margin when the
    // struct belongs to somebody else.
    memset(ev, 0, kSdlEventSize);
    Put32(ev, kWindowIdOffset, static_cast<int>(g_window_id));
    // SDL stamps every real event with SDL_GetTicks(). A zero timestamp is a
    // press that happened at boot -- anything timing a press against its
    // release, or a click against the last one, sees nonsense.
    Put32(ev, 4, static_cast<int>(SdlTicks()));

    switch (s.kind) {
    case Step::Move: {
        const int dx = s.a - g_mouse_x, dy = s.b - g_mouse_y;
        g_mouse_x = s.a;
        g_mouse_y = s.b;
        Put32(ev, 0, static_cast<int>(kSdlMouseMotion));
        Put32(ev, kMotionWhichOff, 0);
        Put32(ev, kMotionStateOff, 0);
        Put32(ev, kMotionXOffset, s.a);
        Put32(ev, kMotionYOffset, s.b);
        Put32(ev, kMotionXRelOffset, dx);
        Put32(ev, kMotionYRelOffset, dy);
        break;
    }
    case Step::Down:
    case Step::RDown:
    case Step::Up:
    case Step::RUp: {
        const bool down = (s.kind == Step::Down || s.kind == Step::RDown);
        const bool right = (s.kind == Step::RDown || s.kind == Step::RUp);
        Put32(ev, 0, static_cast<int>(down ? kSdlMouseButtonDown : kSdlMouseButtonUp));
        Put32(ev, kButtonWhichOff, 0);
        Put8(ev, kButtonOffset, right ? kButtonRight : kButtonLeft);
        Put8(ev, kButtonStateOff, down ? kSdlPressed : kSdlReleased);
        Put8(ev, kButtonClicksOff, 1);
        Put32(ev, kButtonXOffset, g_mouse_x);
        Put32(ev, kButtonYOffset, g_mouse_y);
        break;
    }
    case Step::KeyDown:
    case Step::KeyUp: {
        const bool down = (s.kind == Step::KeyDown);
        Put32(ev, 0, static_cast<int>(down ? kSdlKeyDown : kSdlKeyUp));
        Put8(ev, kKeyStateOffset, down ? kSdlPressed : kSdlReleased);
        Put8(ev, kKeyRepeatOffset, 0);
        Put32(ev, kKeyScanOffset, ScanFor(s.a));
        Put32(ev, kKeySymOffset, s.a);
        break;
    }
    case Step::Wheel:
        // SDL_MouseWheelEvent: which +12, x +16, y +20, direction +24 (normal).
        Put32(ev, 0, static_cast<int>(kSdlMouseWheel));
        Put32(ev, 12, 0);
        Put32(ev, 16, 0);
        Put32(ev, 20, s.a);
        Put32(ev, 24, 0);
        break;
    case Step::Enter:
    case Step::Focus:
        Put32(ev, 0, static_cast<int>(kSdlWindowEventType));
        Put8(ev, kWindowEventIdOffset,
             s.kind == Step::Enter ? kSdlWindowEnter : kSdlWindowFocusGained);
        break;
    case Step::Sleep:
    case Step::Travel:
    case Step::Door:
    case Step::Obstacle:
    case Step::Leave:
    case Step::Next:
        break;
    }
}

void ReadRequest() {
    HANDLE f = CreateFileA(g_req, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    char buf[8192] = {};
    DWORD got = 0;
    ReadFile(f, buf, sizeof(buf) - 1, &got, nullptr);
    CloseHandle(f);
    DeleteFileA(g_req);
    if (!got) return;

    // EVERY BATCH STARTS BY TELLING THE GAME IT HAS FOCUS.
    //
    // Darkest drops input while its window is unfocused, and during a test one
    // of the two games is always the one behind. Measured: the host sat on the
    // "Press [SPACE] to Continue" screen for four minutes taking a scripted
    // space every three seconds, and the first press after it was brought to
    // the front went straight through. Hover still worked unfocused, which is
    // why battle clicks looked "half working" (tooltips yes, actions no).
    //
    // The real window is not touched: SDL only reports a focus change when one
    // happens, so the game believes this until a person actually clicks away.
    g_queue.push_back({Step::Enter, 0, 0});
    g_queue.push_back({Step::Focus, 0, 0});

    int lines = 0;
    std::string line;
    for (DWORD i = 0; i <= got; ++i) {
        const char c = (i == got) ? '\n' : buf[i];
        if (c == '\r') continue;
        if (c != '\n') { line.push_back(c); continue; }
        while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.pop_back();
        const size_t start = line.find_first_not_of(" \t");
        if (start != std::string::npos && line[start] != '#' && line[start] != ';') {
            Enqueue(line.substr(start));
            ++lines;
        }
        line.clear();
    }
    ++g_batches;
    if (!g_window_id) {
        g_window_id = SdlWindowId();
        if (g_window_id) {
            Logf("remote input: no window event seen yet -- SDL says the game's window is id %u",
                 g_window_id);
        }
    }
    Logf("remote input: batch %lu, %d commands (window id %u)", g_batches, lines, g_window_id);
}

// THE ROUTE DRIVER: "travel" and "door" go through the engine's own calls, not
// the screen (2026-09-24).
//
// The map click was the flakiest step in every unattended walk: the right-hand
// panel opened on the inventory tab, the hover had not caught up, the click
// landed a few pixels off. None of that is the mod's to test. So "travel" does
// what the gamepad does for a direction (0x42CF50 -> 0x42C3F0(area, slot)),
// behind the same "may the party travel now" gate 0x42C290 the map click and
// the stick both check, and "door" does what W does at a corridor's end
// (0x7657A0: prop = 0x76E160(); 0x7747C0(RaidDisplay, prop, 0, 1)). Both run
// here, on the game thread, from the SDL_PollEvent hook. Addresses and their
// meaning: research\route_driver_findings.md.
//
// A route step HOLDS THE QUEUE until the party has arrived somewhere else and
// the display is back to exploring, so the next "keydown d" walks the new area
// instead of the fade.
constexpr ptrdiff_t kRaidGlobalRva        = 0x118E2C8;
constexpr ptrdiff_t kRaidDisplayGlobalRva = 0x118E570;
constexpr ptrdiff_t kRaidCurrentArea      = 0x55D0;
constexpr ptrdiff_t kAreaName             = 0x18;    // 4cc
constexpr ptrdiff_t kAreaType             = 0x1C;    // 0 room, 1 corridor
constexpr ptrdiff_t kAreaDoorSlots        = 0x28;    // 8 x 16 bytes, +0 target 4cc
constexpr ptrdiff_t kRdState              = 0x40B0;  // 2 = exploring
constexpr ptrdiff_t kPropKind             = 0x0C;
constexpr ptrdiff_t kFnTravelGate         = 0x42C290;
constexpr ptrdiff_t kFnTravelSlot         = 0x42C3F0;
constexpr ptrdiff_t kFnInteractableProp   = 0x76E160;
constexpr ptrdiff_t kFnInteractWithProp   = 0x7747C0;
constexpr int kNoDoor = 0x656E6F6E;   // 'none'
constexpr int kStateExploring = 2;
constexpr DWORD kRouteStartLimitMs = 15000;
constexpr DWORD kRouteArriveLimitMs = 20000;

struct RouteState {
    bool issued = false;
    DWORD first_try = 0;
    DWORD issued_at = 0;
    uintptr_t from = 0;
    DWORD arrived_at = 0;
    bool said_waiting = false;
} g_route;

uintptr_t GameBase() { return reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)); }

bool ReadPtr(uintptr_t addr, uintptr_t* out) {
    __try { *out = *reinterpret_cast<uintptr_t*>(addr); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool ReadInt(uintptr_t addr, int* out) {
    __try { *out = *reinterpret_cast<int*>(addr); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool CallGate(bool* ok) {
    using Fn = bool (*)();
    __try { *ok = reinterpret_cast<Fn>(GameBase() + kFnTravelGate)(); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool CallTravel(uintptr_t area, unsigned slot) {
    using Fn = void (*)(uintptr_t, unsigned);
    __try { reinterpret_cast<Fn>(GameBase() + kFnTravelSlot)(area, slot); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool CallInteractableProp(uintptr_t* prop) {
    using Fn = uintptr_t (*)();
    __try { *prop = reinterpret_cast<Fn>(GameBase() + kFnInteractableProp)(); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
bool CallInteract(uintptr_t rd, uintptr_t prop) {
    using Fn = char (*)(uintptr_t, uintptr_t, int, char);
    __try { reinterpret_cast<Fn>(GameBase() + kFnInteractWithProp)(rd, prop, 0, 1); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

void Name4(uintptr_t area, char out[5]) {
    int v = 0;
    if (!area || !ReadInt(area + kAreaName, &v)) v = 0x3F3F3F3F;   // "????"
    memcpy(out, &v, 4);
    out[4] = '\0';
}

// 0 = still working (hold the queue), 1 = arrived, -1 = gave up (logged).
int RouteStep(const Step& s) {
    const DWORD now = GetTickCount();
    if (!g_route.first_try) g_route.first_try = now;
    const char* what = (s.kind == Step::Travel) ? "travel" : "door";

    uintptr_t raid = 0, rd = 0, cur = 0;
    int state = -1;
    const bool live = ReadPtr(GameBase() + kRaidGlobalRva, &raid) && raid &&
                      ReadPtr(GameBase() + kRaidDisplayGlobalRva, &rd) && rd &&
                      ReadPtr(raid + kRaidCurrentArea, &cur) && ReadInt(rd + kRdState, &state);

    if (g_route.issued) {
        // Arrived = a new area and the display back to exploring -- or a new area
        // for 4 s, because a room with a fight in it never goes back to exploring.
        if (live && cur && cur != g_route.from && !g_route.arrived_at) g_route.arrived_at = now;
        if (live && cur && cur != g_route.from &&
            (state == kStateExploring || now - g_route.arrived_at > 4000)) {
            char a[5], b[5];
            Name4(g_route.from, a);
            Name4(cur, b);
            Logf("route: %s done -- \"%s\" -> \"%s\" in %lu ms (display state %d)", what, a, b,
                 static_cast<unsigned long>(now - g_route.issued_at), state);
            return 1;
        }
        if (now - g_route.issued_at > kRouteArriveLimitMs) {
            char a[5];
            Name4(cur, a);
            Logf("route: %s was asked for %lu s ago and the party is still in \"%s\" "
                 "(display state %d) -- giving up on this step", what,
                 static_cast<unsigned long>(kRouteArriveLimitMs / 1000), a, state);
            return -1;
        }
        return 0;
    }

    if (now - g_route.first_try > kRouteStartLimitMs) {
        char a[5];
        Name4(cur, a);
        Logf("route: the game would not allow \"%s\" for %lu s (area \"%s\", display state %d)"
             " -- giving up on this step", what,
             static_cast<unsigned long>(kRouteStartLimitMs / 1000), a, state);
        return -1;
    }
    if (!live || !cur || state != kStateExploring) return 0;

    if (s.kind == Step::Travel) {
        int type = -1;
        if (!ReadInt(cur + kAreaType, &type)) return 0;
        char here[5];
        Name4(cur, here);
        if (type != 0) {
            if (!g_route.said_waiting) {
                g_route.said_waiting = true;
                Logf("route: travel waits -- the party is in corridor \"%s\"; the engine only "
                     "travels by map from a room (walk to the end and use \"door\")", here);
            }
            return 0;
        }
        int names[8] = {};
        for (int i = 0; i < 8; ++i) ReadInt(cur + kAreaDoorSlots + i * 0x10, &names[i]);
        int slot = -1;
        if (s.b == 1) {
            for (int i = 0; i < 8; ++i) if (names[i] == s.a) { slot = i; break; }
        } else if (s.a >= 0) {
            slot = s.a;
        } else {
            for (int i = 0; i < 8; i += 2) if (names[i] != kNoDoor && names[i]) { slot = i; break; }
        }
        if (slot < 0 || names[slot] == kNoDoor || !names[slot]) {
            char list[64] = {};
            for (int i = 0; i < 8; ++i) {
                if (names[i] == kNoDoor || !names[i]) continue;
                char n[5];
                memcpy(n, &names[i], 4);
                n[4] = '\0';
                char one[12];
                sprintf_s(one, "%d=%s ", i, n);
                strcat_s(list, one);
            }
            Logf("route: room \"%s\" has no such exit -- its exits: %s", here,
                 list[0] ? list : "(none)");
            return -1;
        }
        bool ok = false;
        if (!CallGate(&ok)) {
            Logf("route: the travel gate crashed -- giving up on this step");
            return -1;
        }
        if (!ok) return 0;   // fade, a queued action, a hero still moving: try next frame
        char to[5];
        memcpy(to, &names[slot], 4);
        to[4] = '\0';
        if (!CallTravel(cur, static_cast<unsigned>(slot))) {
            Logf("route: the engine's travel call crashed -- giving up on this step");
            return -1;
        }
        Logf("route: travel from room \"%s\" through exit %d (\"%s\")", here, slot, to);
    } else {
        uintptr_t prop = 0;
        if (!CallInteractableProp(&prop)) {
            Logf("route: looking for the door in reach crashed -- giving up on this step");
            return -1;
        }
        int kind = -1;
        if (!prop || !ReadInt(prop + kPropKind, &kind) || kind > 1) {
            if (!g_route.said_waiting) {
                g_route.said_waiting = true;
                Logf("route: door waits -- nothing the W key could use is in reach yet");
            }
            return 0;
        }
        if (!CallInteract(rd, prop)) {
            Logf("route: using the door crashed -- giving up on this step");
            return -1;
        }
        char here[5];
        Name4(cur, here);
        Logf("route: door -- used what W would use in \"%s\"", here);
    }
    g_route.issued = true;
    g_route.issued_at = now;
    g_route.from = cur;
    return 0;
}

// "leave": leave the dungeon for the Hamlet, as the expedition's retreat button
// does once its question is answered yes -- QuestInfo::ShowRetreatButton's
// confirm handler 0x74CE00 (decomp addr_0x1407444C0: the "/general/map/
// exit_dungeon" sound, then 0x612BF0, the raid's own exit). Out of fights only,
// with the party exploring. Test harness only (remote input is a [diag] switch).
constexpr ptrdiff_t kFnLeaveDungeon = 0x74CE00;

int LeaveStep() {
    static const unsigned char kPrologue[] = {0x48, 0x83, 0xEC, 0x68, 0x48, 0x8D, 0x44, 0x24,
                                              0x20, 0x48, 0x89, 0x44, 0x24, 0x78, 0x48, 0xC7};
    const DWORD now = GetTickCount();
    if (!g_route.first_try) g_route.first_try = now;
    uintptr_t raid = 0, rd = 0;
    int state = -1;
    const bool live = ReadPtr(GameBase() + kRaidGlobalRva, &raid) && raid &&
                      ReadPtr(GameBase() + kRaidDisplayGlobalRva, &rd) && rd &&
                      ReadInt(rd + kRdState, &state);
    if (!live || state != kStateExploring) {
        if (now - g_route.first_try > kRouteStartLimitMs) {
            Logf("route: leave -- the party was not exploring for %lu s (display state %d) "
                 "-- giving up on this step", static_cast<unsigned long>(kRouteStartLimitMs / 1000),
                 state);
            return -1;
        }
        return 0;
    }
    const uintptr_t fn = GameBase() + kFnLeaveDungeon;
    if (memcmp(reinterpret_cast<void*>(fn), kPrologue, sizeof(kPrologue)) != 0) {
        Logf("route: leave -- the game's leave-the-dungeon code is not where this build has it");
        return -1;
    }
    __try {
        reinterpret_cast<void (*)(uintptr_t, uintptr_t)>(fn)(0, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("route: leave -- leaving the dungeon crashed");
        return -1;
    }
    Logf("route: leave -- the party leaves the dungeon for the Hamlet");
    return 1;
}

// "next": the expedition results screen's Next. RaidResultsDisplay::ProgressToTown
// (0x7A2A50, named by its own error message) plays a click and sets the game
// state to 12, as_raid_results_finish; the engine then takes the party home.
// The state is written here as ProgressToTown writes it, only while the results
// screen is up (11). Test harness only.
int NextStep() {
    const DWORD now = GetTickCount();
    if (!g_route.first_try) g_route.first_try = now;
    int* state = reinterpret_cast<int*>(GameBase() + off::kGlobal_GameState);
    int cur = -1;
    ReadInt(reinterpret_cast<uintptr_t>(state), &cur);
    if (cur != 11) {
        if (now - g_route.first_try > kRouteArriveLimitMs) {
            Logf("route: next -- no results screen came up (game state %d) -- giving up", cur);
            return -1;
        }
        return 0;
    }
    __try {
        *reinterpret_cast<volatile int*>(state) = 12;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
    Logf("route: next -- results screen done, the party goes home");
    return 1;
}

// "obstacle": the item button of an obstacle dialog (the Shipwreck's shovel),
// pressed through the engine's own handler (2026-09-24).
//
// The dialog is immediate-mode: Overlay_Event::ShowObstacle 0x70F3C0 rebuilds,
// every frame, a std::function holding its "use the item" closure (RTTI:
// ShowObstacle <lambda_3>, _Func_impl vtable 0xEC8460) and hands it to the item
// slot's render 0x7E8050 as its 4th argument, which passes it to the button
// that calls it on a click. There is no stored handler to call later. So the
// slot render is hooked, and on the frame an "obstacle" step is waiting, the
// closure it was given is called once -- exactly what the click would call:
// check the item is in the inventory, take one, apply the obstacle's result,
// close the dialog (lambda_3 body 0x70FF50). Research:
// research\decomp\addr_0x140702F50.txt.
constexpr ptrdiff_t kFnItemSlotRender   = 0x7E8050;
constexpr ptrdiff_t kVtObstacleUseItem  = 0xEC8460;
constexpr unsigned char kItemSlotPrologue[] = {0x48, 0x8B, 0xC4, 0x4C, 0x89, 0x48, 0x20};

using ItemSlotRenderFn = char* (*)(char*, long long*, void*, long long*, long long*, char,
                                   float**, int*, char, float*, long long*, char);
ItemSlotRenderFn g_slot_render_orig = nullptr;
bool g_obstacle_wanted = false;
bool g_obstacle_fired = false;

bool CallStoredFunction(uintptr_t impl) {
    using DoCall = void (*)(uintptr_t);
    __try {
        const uintptr_t vt = *reinterpret_cast<uintptr_t*>(impl);
        reinterpret_cast<DoCall>(*reinterpret_cast<uintptr_t*>(vt + 0x10))(impl);   // _Do_call
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

// HUNGER (test runs only -- this hook exists only with [diag] remote_input). The
// game's "growing hunger" prompt (Overlay_Event::ShowHunger) waits for a click
// the route never makes; a long expedition always meets it. Its two buttons'
// closures are RTTI ShowHunger <lambda_1> / <lambda_2>, _Func_impl vtables
// 0xEC8890 / 0xEC8498 (researchtable_index.csv, build 6AE4C882). Whichever
// reaches an item slot is pressed through its own handler, <lambda_1> first.
constexpr ptrdiff_t kVtHungerButton1 = 0xEC8890;
constexpr ptrdiff_t kVtHungerButton2 = 0xEC8498;
int g_hunger_only2_frames = 0;

int HungerButton(long long* fn, uintptr_t* impl) {
    __try {
        *impl = static_cast<uintptr_t>(fn[7]);
        if (!*impl) return 0;
        const uintptr_t vt = *reinterpret_cast<uintptr_t*>(*impl);
        return vt == GameBase() + kVtHungerButton1 ? 1 : vt == GameBase() + kVtHungerButton2 ? 2 : 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

bool IsObstacleUseItem(long long* fn, uintptr_t* impl) {
    __try {
        *impl = static_cast<uintptr_t>(fn[7]);   // std::function's _Impl pointer (+0x38)
        return *impl && *reinterpret_cast<uintptr_t*>(*impl) == GameBase() + kVtObstacleUseItem;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

char* ItemSlotRenderDetour(char* out, long long* slot, void* p3, long long* on_click,
                           long long* p5, char p6, float** p7, int* p8, char p9, float* p10,
                           long long* p11, char p12) {
    uintptr_t impl = 0;
    if (on_click) {
        const int hunger = HungerButton(on_click, &impl);
        // <lambda_2> alone for a while means <lambda_1> is not an item slot: press 2.
        if (hunger == 1 || (hunger == 2 && ++g_hunger_only2_frames > 60)) {
            g_hunger_only2_frames = 0;
            const bool ok = CallStoredFunction(impl);
            Logf("route: hunger -- the game's hunger prompt answered with its button %d "
                 "(<lambda_%d>)%s", hunger, hunger, ok ? "" : " -- it crashed");
        }
    }
    impl = 0;
    if (g_obstacle_wanted && on_click && IsObstacleUseItem(on_click, &impl)) {
        g_obstacle_wanted = false;
        g_obstacle_fired = true;
        if (!CallStoredFunction(impl)) {
            Logf("route: the obstacle's item button crashed when pressed");
        }
    }
    return g_slot_render_orig(out, slot, p3, on_click, p5, p6, p7, p8, p9, p10, p11, p12);
}

void InstallObstacleHook() {
    void* target = reinterpret_cast<void*>(GameBase() + kFnItemSlotRender);
    if (memcmp(target, kItemSlotPrologue, sizeof(kItemSlotPrologue)) != 0) {
        Logf("remote input: the item-slot render at 0x%llX is not the expected code -- "
             "\"obstacle\" will not work", static_cast<unsigned long long>(kFnItemSlotRender));
        return;
    }
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) return;
    void* orig = nullptr;
    if (MH_CreateHook(target, reinterpret_cast<void*>(&ItemSlotRenderDetour), &orig) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        Logf("remote input: could not hook the item-slot render -- \"obstacle\" will not work");
        return;
    }
    g_slot_render_orig = reinterpret_cast<ItemSlotRenderFn>(orig);
}

// CURIOS IN CORRIDORS (test runs only -- installed with [diag] remote_input, host
// only). Walking past a corridor curio opens Overlay_Event::ShowCurio (0x7107C0,
// this = the overlay, its state at +0xD88: 2 = waiting for a choice), and the route
// has no answer, so the 2026-12-07 full Cove run stood in coBH at a Fish Carcass.
// The panel's X is ShowCurio <lambda_3> (_Func_impl vtable 0xEC8508, _Do_call
// 0x714270): it only checks state 2 and closes the panel -- the curio is left
// alone, as a player walking on would. Its closure holds just the overlay
// (+8), so the same closure is built here and called once per showing.
// (<lambda_2>, 0xEC8660, is "investigate"; research: tools/disasm.py on both.)
constexpr ptrdiff_t kFnShowCurio = 0x7107C0;
constexpr ptrdiff_t kVtCurioLeave = 0xEC8508;
constexpr unsigned char kShowCurioPrologue[] = {0x48, 0x8B, 0xC4, 0x55, 0x53, 0x56, 0x57,
                                                0x41, 0x54, 0x41, 0x55, 0x41, 0x56};
using ShowCurioFn = void (*)(uintptr_t self, uintptr_t raid_display);
ShowCurioFn g_show_curio_orig = nullptr;
uintptr_t g_curio_left = 0;

void ShowCurioDetour(uintptr_t self, uintptr_t raid_display) {
    g_show_curio_orig(self, raid_display);
    if (CurrentRole() != Role::Host || !self) return;
    int state = 0;
    __try { state = *reinterpret_cast<volatile int*>(self + 0xD88); }
    __except (EXCEPTION_EXECUTE_HANDLER) { return; }
    if (state != 2) { g_curio_left = 0; return; }
    static int keep = -1;                 // [diag] test_keep_curio=1: a test answers it by clicks
    if (keep < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        if (char* slash = strrchr(ini, '\\')) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        keep = GetPrivateProfileIntA("diag", "test_keep_curio", 0, ini) == 1;
    }
    if (keep) return;
    if (g_curio_left == self) return;
    g_curio_left = self;
    uintptr_t closure[2] = {GameBase() + kVtCurioLeave, self};
    const bool ok = CallStoredFunction(reinterpret_cast<uintptr_t>(closure));
    Logf("route: curio -- left alone with the panel's X (the engine's own handler)%s",
         ok ? "" : " -- it crashed");
}

void InstallCurioLeaveHook() {
    void* target = reinterpret_cast<void*>(GameBase() + kFnShowCurio);
    if (memcmp(target, kShowCurioPrologue, sizeof(kShowCurioPrologue)) != 0) {
        Logf("remote input: ShowCurio is not the expected code -- corridor curios will wait");
        return;
    }
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) return;
    void* orig = nullptr;
    if (MH_CreateHook(target, reinterpret_cast<void*>(&ShowCurioDetour), &orig) != MH_OK ||
        MH_EnableHook(target) != MH_OK) {
        Logf("remote input: could not hook ShowCurio -- corridor curios will wait");
        return;
    }
    g_show_curio_orig = reinterpret_cast<ShowCurioFn>(orig);
}

// 0 = waiting for the dialog, 1 = pressed, -1 = gave up.
int ObstacleStep() {
    const DWORD now = GetTickCount();
    if (!g_route.first_try) {
        g_route.first_try = now;
        g_obstacle_fired = false;
        g_obstacle_wanted = g_slot_render_orig != nullptr;
    }
    if (g_obstacle_fired) {
        g_obstacle_fired = false;
        Logf("route: obstacle -- pressed the dialog's item button (the engine's own handler)");
        return 1;
    }
    if (now - g_route.first_try > kRouteStartLimitMs) {
        g_obstacle_wanted = false;
        Logf("route: no obstacle dialog with an item button showed up in %lu s -- giving up "
             "on this step", static_cast<unsigned long>(kRouteStartLimitMs / 1000));
        return -1;
    }
    return 0;
}

} // namespace

void InstallRemoteInput(int enabled) {
    g_enabled = (enabled != 0);
    if (!g_enabled) return;
    PathBesideExe("ddcoop-input.req", g_req, sizeof(g_req));
    PathBesideExe("ddcoop-input.done", g_done, sizeof(g_done));
    DeleteFileA(g_req);
    DeleteFileA(g_done);
    InstallObstacleHook();
    InstallCurioLeaveHook();
    Logf("remote input ON  write commands into %s", g_req);
}

bool RemoteInputActive() { return g_enabled && !g_queue.empty(); }

// The host's Hamlet input, replayed here (hamlet_mirror.cpp). Window pixels.
void RemoteInjectMirror(int kind, int a, int b) {
    auto push = [](Step::Kind k, int x, int y) {
        Step s{k, x, y};
        s.mirror = true;
        g_queue.push_back(s);
    };
    // FOCUS BEFORE EVERY PRESS, not once. Darkest drops presses while its window is
    // unfocused (see ReadRequest) and keeps showing hovers, so a guest whose window
    // was not the active one took the host's Blacksmith click as a hover -- every
    // time, on 2026-10-23, while the one launched last (and so focused) followed.
    // Claiming focus once per process held only until the first real focus change.
    if (kind == kMirrorLeftDown || kind == kMirrorRightDown || kind == kMirrorKeyDown) {
        push(Step::Enter, 0, 0);
        push(Step::Focus, 0, 0);
    }
    // A PRESS ONLY COUNTS ON WHAT IS ALREADY HOVERED. The town opens a building
    // when the button goes down over one it has highlighted, and the highlight
    // follows the mouse a frame or more behind: a press that arrived 50 ms after
    // the mouse jumped onto the Blacksmith was a hover on one machine and a click
    // on the other (2026-10-23). So a press somewhere new rests on its spot first.
    // And no motion between press and release where there was none -- a move
    // while the button is held is how a drag begins.
    const bool press = kind == kMirrorLeftDown || kind == kMirrorRightDown;
    const bool release = kind == kMirrorLeftUp || kind == kMirrorRightUp;
    if ((press || release || kind == kMirrorMove) &&
        (a != g_mirror_last_x || b != g_mirror_last_y)) {
        push(Step::Move, a, b);
        if (press) push(Step::Sleep, 150, 0);
        g_mirror_last_x = a;
        g_mirror_last_y = b;
    }
    switch (kind) {
    case kMirrorMove:      break;
    case kMirrorLeftDown:  push(Step::Down, a, b); break;
    case kMirrorLeftUp:    push(Step::Up, a, b); break;
    case kMirrorRightDown: push(Step::RDown, a, b); break;
    case kMirrorRightUp:   push(Step::RUp, a, b); break;
    case kMirrorWheel:     push(Step::Wheel, a, 0); break;
    case kMirrorKeyDown:   push(Step::KeyDown, a, 0); break;
    case kMirrorKeyUp:     push(Step::KeyUp, a, 0); break;
    default: return;
    }
    if (g_queue.size() > 256) {        // a guest that cannot keep up drops the oldest
        while (g_queue.size() > 256) g_queue.pop_front();
    }
}

void RemoteInjectMark(void (*fn)(int), int arg) {
    Step s{Step::Mark, arg, 0};
    s.fn = fn;
    g_queue.push_back(s);
}

int RemoteDropMirror() {
    int dropped = 0;
    for (auto it = g_queue.begin(); it != g_queue.end();) {
        if (it->mirror) {
            it = g_queue.erase(it);
            ++dropped;
        } else {
            ++it;
        }
    }
    // Let go of whatever the mirror is holding down: a press whose release was
    // dropped would leave the game dragging.
    if (g_mirror_left) g_queue.push_back({Step::Up, 0, 0});
    if (g_mirror_right) g_queue.push_back({Step::RUp, 0, 0});
    if (g_mirror_key) g_queue.push_back({Step::KeyUp, g_mirror_key, 0});
    g_mirror_left = g_mirror_right = false;
    g_mirror_key = 0;
    g_mirror_last_x = g_mirror_last_y = -1;
    return dropped;
}

unsigned long RemoteMirrorDelivered() { return g_mirror_delivered; }

bool RemoteMirrorQueued() {
    for (const Step& s : g_queue) {
        if (s.mirror) return true;
    }
    return false;
}

bool RemoteInjectKey(const char* name) {
    if (!name || !g_queue.empty()) return false;
    const int sym = KeySym(name);
    if (!sym) return false;
    g_queue.push_back({Step::Enter, 0, 0});
    g_queue.push_back({Step::Focus, 0, 0});
    g_queue.push_back({Step::KeyDown, sym, 0});
    g_queue.push_back({Step::KeyUp, sym, 0});
    g_next_due = GetTickCount();
    return true;
}

// Learn the window from the game's own events. Any window event carries it at
// the same offset, so this does not need to know which kind it is looking at.
void RemoteNoteEvent(const void* sdl_event) {
    if (g_window_id || !sdl_event) return;
    unsigned type = 0;
    memcpy(&type, sdl_event, sizeof(type));
    // SDL_WINDOWEVENT counts too, and it matters that it does: with nobody at
    // the keyboard there are no real mouse or key events to learn from, and a
    // window event (focus, move, expose) is the only one that ever arrives in an
    // unattended session.
    constexpr unsigned kSdlWindowEvent = 0x200;
    if (type != kSdlMouseMotion && type != kSdlMouseButtonDown && type != kSdlKeyDown &&
        type != kSdlKeyUp && type != kSdlWindowEvent) {
        return;
    }
    unsigned id = 0;
    memcpy(&id, static_cast<const char*>(sdl_event) + kWindowIdOffset, sizeof(id));
    if (id) g_window_id = id;
}

// Hand the game the next scripted event, if one is due. Called from the
// SDL_PollEvent hook before the real queue is touched.
bool RemoteNextEvent(void* sdl_event) {
    if (!g_enabled && g_queue.empty()) return false;
    ++g_asks;
    if (g_queue.empty() || !sdl_event) return false;
    const DWORD now = GetTickCount();
    if (now < g_next_due) return false;

    const Step::Kind fk = g_queue.front().kind;
    if (fk == Step::Travel || fk == Step::Door || fk == Step::Obstacle || fk == Step::Leave ||
        fk == Step::Next) {
        const int r = fk == Step::Obstacle ? ObstacleStep()
                    : fk == Step::Leave    ? LeaveStep()
                    : fk == Step::Next     ? NextStep()
                                           : RouteStep(g_queue.front());
        if (r == 0) return false;
        g_route = RouteState{};
        g_queue.pop_front();
        g_next_due = now + GapFor(Step::Sleep);
        if (g_queue.empty()) g_finishing = true;
        return false;
    }

    // A marker (RemoteInjectMark): the step before it was handed over at least one
    // poll ago and its gap has passed, so the game has acted on it. It costs the
    // game no event and no gap.
    while (!g_queue.empty() && g_queue.front().kind == Step::Mark) {
        const Step m = g_queue.front();
        g_queue.pop_front();
        if (m.fn) m.fn(m.a);
    }
    if (g_queue.empty()) {
        g_finishing = true;
        return false;
    }

    const Step s = g_queue.front();
    g_queue.pop_front();
    g_next_due = now + (s.kind == Step::Sleep ? static_cast<DWORD>(s.a) : GapFor(s.kind));
    if (g_queue.empty()) g_finishing = true;

    if (s.kind == Step::Sleep) return false;
    g_last_mirror = s.mirror;
    g_last_gated = s.gated;
    g_last_mirror_only = s.mirror_only;
    if (s.mirror) {
        ++g_mirror_delivered;
        switch (s.kind) {
        case Step::Down:    g_mirror_left = true; break;
        case Step::Up:      g_mirror_left = false; break;
        case Step::RDown:   g_mirror_right = true; break;
        case Step::RUp:     g_mirror_right = false; break;
        case Step::KeyDown: g_mirror_key = s.a; break;
        case Step::KeyUp:   if (g_mirror_key == s.a) g_mirror_key = 0; break;
        default: break;
        }
    }
    Compose(sdl_event, s);
    ++g_sent;
    return true;
}

bool RemoteLastWasMirror() { return g_last_mirror; }
bool RemoteLastWasGated() { return g_last_gated; }
bool RemoteLastWasMirrorOnly() { return g_last_mirror_only; }

void PollRemoteInput() {
    if (!g_enabled) return;
    const DWORD now = GetTickCount();
    if (!g_queue.empty()) {
        // A batch that stops moving is the one failure this whole mechanism can
        // have, and it is silent: the script just waits. So say which of the two
        // it is -- the game never asking for an event (the hook is not on the
        // road its input takes) or asking and not being due (a timing bug here).
        if (now - g_stuck_report >= 2000) {
            g_stuck_report = now;
            Logf("remote input: %d step(s) still queued; the game has asked for an "
                 "event %lu time(s), next step due in %ld ms",
                 static_cast<int>(g_queue.size()), g_asks,
                 static_cast<long>(g_next_due - now));
        }
        return;
    }

    // The last command's own gap has to pass before the batch counts as
    // finished. Announcing it a frame early would let a script screenshot the
    // frame before the click it just asked for had been acted on -- the exact
    // race this mechanism exists to remove.
    if (g_finishing) {
        if (now < g_next_due) return;
        g_finishing = false;
        HANDLE m = CreateFileA(g_done, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (m != INVALID_HANDLE_VALUE) CloseHandle(m);
        Logf("remote input: batch %lu done (%lu events sent in all)", g_batches, g_sent);
        return;
    }

    if (now - g_last_poll < 100) return;
    g_last_poll = now;
    if (GetFileAttributesA(g_req) == INVALID_FILE_ATTRIBUTES) return;
    ReadRequest();
    if (!g_queue.empty()) {
        DeleteFileA(g_done);
        g_next_due = now;
    }
}

} // namespace ddc
