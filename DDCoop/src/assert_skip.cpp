// assert_skip.cpp -- dismiss the game's assert dialogs for unattended runs.
//
// Booting straight into a raid (-profile/-firstroombattle) trips at least two
// asserts before the battle is playable:
//
//     Assert Failed:
//     (storage_device_data != nullptr)
//     StorageManager::IO_MountDevice in storage_manager.cpp line 1180
//     Couldn't find storage device 0
//     ESC to skip
//
// They are harmless -- ESC continues and everything works -- but they block
// automated testing.
//
// WHAT DID NOT WORK
//   * PostMessage(WM_KEYDOWN, VK_ESCAPE): SDL2 reads raw input, not posted
//     messages.
//   * keybd_event after SetForegroundWindow: Windows blocks a background
//     process from taking the foreground.
//   * Short-circuiting the assert handler and returning 0 or 1: the first
//     dialog goes away, but a second one still appears, and guessing a return
//     code means guessing at logic we cannot see.
//
// WHAT THIS DOES INSTEAD
// Press ESC the way a human does, from inside the process. The assert handler
// is hooked only to know *when* a dialog is up; the original runs untouched.
// While it is up, the SDL entry points the game reads input through are made to
// report ESC:
//
//     SDL_PollEvent        -> hand back a synthetic SDL_KEYDOWN/KEYUP for ESC
//     SDL_GetKeyboardState -> report the ESC scancode as held
//
// Both are covered because a wait loop may use either. The engine then runs its
// own dismissal path exactly as if the key had been pressed, so nothing is
// skipped or faked beyond the keystroke itself.
//
// OFF by default: suppressing asserts during real work would hide the engine
// telling us we broke something.

#include "assert_skip.h"

#include <windows.h>
#include <cstring>

#include "../../third_party/minhook/include/MinHook.h"
#include "log.h"
#include "resolve.h"

namespace ddc {
namespace {

constexpr const char* kAnchor =
    "Assert Failed:\n\n%s\n\n%s in %s line %d\n\n%s\n\n\nESC to skip\n";

// SDL2 constants, inlined so the mod does not need the SDL headers.
constexpr uint32_t kSdlKeyDown = 0x300;
constexpr uint32_t kSdlKeyUp = 0x301;
constexpr int kScancodeEscape = 41;   // SDL_SCANCODE_ESCAPE
constexpr int kKeycodeEscape = 27;    // SDLK_ESCAPE ('\033')

// SDL_KeyboardEvent field offsets within SDL_Event.
constexpr size_t kEvType = 0;
constexpr size_t kEvTimestamp = 4;
constexpr size_t kEvWindowId = 8;
constexpr size_t kEvState = 12;
constexpr size_t kEvRepeat = 13;
constexpr size_t kEvScancode = 16;
constexpr size_t kEvSym = 20;

using AssertFn = unsigned(*)(void* info);
using PollEventFn = int(*)(void* event);
using GetKeyStateFn = const uint8_t*(*)(int* numkeys);

AssertFn g_assert_original = nullptr;
PollEventFn g_poll_original = nullptr;
GetKeyStateFn g_keystate_original = nullptr;

volatile long g_in_assert = 0;
unsigned long g_dismissed = 0;

// 0 = idle, 1 = deliver keydown next, 2 = deliver keyup next
int g_inject_phase = 0;
unsigned g_polls_since_inject = 0;

uint8_t g_keystate[512];

int PollDetour(void* event) {
    if (g_in_assert && event) {
        // Re-arm periodically: one press may be consumed before the dialog is
        // ready to listen, and there is more than one dialog to get through.
        if (g_inject_phase == 0 && ++g_polls_since_inject > 30) {
            g_polls_since_inject = 0;
            g_inject_phase = 1;
        }
        if (g_inject_phase == 1 || g_inject_phase == 2) {
            // sizeof(SDL_Event) is 56 (its union ends with Uint8 padding[56]).
            // Clearing 64 overruns the caller's stack buffer by 8 bytes, which
            // corrupted the assert handler's frame and sent it recursive.
            auto* e = static_cast<uint8_t*>(event);
            memset(e, 0, 56);
            *reinterpret_cast<uint32_t*>(e + kEvType) =
                (g_inject_phase == 1) ? kSdlKeyDown : kSdlKeyUp;
            *reinterpret_cast<uint32_t*>(e + kEvTimestamp) = GetTickCount();
            *reinterpret_cast<uint32_t*>(e + kEvWindowId) = 0;
            e[kEvState] = (g_inject_phase == 1) ? 1 : 0;   // SDL_PRESSED / RELEASED
            e[kEvRepeat] = 0;
            *reinterpret_cast<int32_t*>(e + kEvScancode) = kScancodeEscape;
            *reinterpret_cast<int32_t*>(e + kEvSym) = kKeycodeEscape;
            g_inject_phase = (g_inject_phase == 1) ? 2 : 0;
            return 1;   // an event is available
        }
    }
    return g_poll_original ? g_poll_original(event) : 0;
}

const uint8_t* KeyStateDetour(int* numkeys) {
    const uint8_t* real = g_keystate_original ? g_keystate_original(numkeys) : nullptr;
    if (!g_in_assert || !real) return real;

    // Copy the real state and add ESC, so nothing else about the keyboard lies.
    int n = numkeys && *numkeys > 0 ? *numkeys : 512;
    if (n > static_cast<int>(sizeof(g_keystate))) n = static_cast<int>(sizeof(g_keystate));
    memcpy(g_keystate, real, static_cast<size_t>(n));
    g_keystate[kScancodeEscape] = 1;
    return g_keystate;
}

unsigned AssertDetour(void* info) {
    // If an assert fires while we are already handling one, do not stack
    // another injection session on top of it.
    if (g_in_assert) {
        Logf("assert (nested) -- passing straight through");
        return g_assert_original ? g_assert_original(info) : 0;
    }
    InterlockedIncrement(&g_in_assert);
    ++g_dismissed;
    g_inject_phase = 1;         // start pressing immediately
    g_polls_since_inject = 0;
    Logf("assert #%lu -- dialog up, injecting ESC through SDL until it clears", g_dismissed);

    // Let the game's own handler run and dismiss itself normally.
    const unsigned r = g_assert_original ? g_assert_original(info) : 0;

    InterlockedDecrement(&g_in_assert);
    g_inject_phase = 0;
    Logf("assert #%lu dismissed (handler returned %u)", g_dismissed, r);
    return r;
}

bool HookExport(const char* dll, const char* fn, void* detour, void** original) {
    HMODULE m = GetModuleHandleA(dll);
    if (!m) {
        Logf("assert skip: %s not loaded", dll);
        return false;
    }
    void* target = reinterpret_cast<void*>(GetProcAddress(m, fn));
    if (!target) {
        Logf("assert skip: %s!%s not found", dll, fn);
        return false;
    }
    if (MH_CreateHook(target, detour, original) != MH_OK || MH_EnableHook(target) != MH_OK) {
        Logf("assert skip: failed to hook %s!%s", dll, fn);
        return false;
    }
    return true;
}

} // namespace

bool InstallAssertSkip(const Resolver& res) {
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) {
        Logf("assert skip: MH_Initialize failed (%d)", static_cast<int>(init));
        return false;
    }

    const uintptr_t fn = res.ResolveByStringAnchor(kAnchor);
    if (!fn) {
        Logf("assert skip: could not resolve the assert handler");
        return false;
    }
    void* orig = nullptr;
    if (MH_CreateHook(reinterpret_cast<void*>(fn), reinterpret_cast<void*>(&AssertDetour), &orig) != MH_OK ||
        MH_EnableHook(reinterpret_cast<void*>(fn)) != MH_OK) {
        Logf("assert skip: failed to hook the assert handler");
        return false;
    }
    g_assert_original = reinterpret_cast<AssertFn>(orig);

    const bool poll = HookExport("SDL2.dll", "SDL_PollEvent",
                                 reinterpret_cast<void*>(&PollDetour),
                                 reinterpret_cast<void**>(&g_poll_original));
    const bool keys = HookExport("SDL2.dll", "SDL_GetKeyboardState",
                                 reinterpret_cast<void*>(&KeyStateDetour),
                                 reinterpret_cast<void**>(&g_keystate_original));

    Logf("assert skip ON  handler rva=0x%llX  SDL_PollEvent=%s SDL_GetKeyboardState=%s",
         static_cast<unsigned long long>(fn - res.module_base()),
         poll ? "hooked" : "MISSING", keys ? "hooked" : "MISSING");
    return poll || keys;
}

unsigned long AssertsSkipped() { return g_dismissed; }

} // namespace ddc
