// input_gate.cpp -- stop a player acting for actors they do not own.
//
// WHERE THE GATE SITS
// Darkest Dungeon imports SDL_PollEvent, and every mouse click, keypress and
// controller press reaches the game through it. That makes it a single choke
// point covering every UI element at once -- no need to find, and keep finding
// after each patch, the particular widget behind a skill button.
//
// It is IAT-patched from DllMain for the same reason the single-instance bypass
// is: one VirtualProtect and a pointer write, which is safe under the loader
// lock where MinHook's trampolines and thread suspension would not be.
//
// WHAT IT BLOCKS, AND WHY SO LITTLE
// Only committing input -- mouse buttons, controller buttons, most keys -- and
// only while BOTH of these hold:
//
//   * the engine is in bs_turn_select_skill or bs_turn_select_targets, the two
//     states where it is actually waiting for a decision, and
//   * the actor it is waiting on belongs to the other player.
//
// Mouse MOTION is never blocked, so the other player's turn stays readable: the
// cursor moves, tooltips work, hovering a monster still shows its stats. You
// just cannot act.
//
// Everything else passes untouched -- menus, town, inventory, a resolved
// battle, an AI actor, or any situation the mod cannot confidently describe.
// TurnInput::Unknown is treated as Local for exactly this reason: taking input
// away from a live game is the most user-hostile thing this mod does, so the
// failure mode is deliberately "a stray click gets through", never "the player
// cannot use their own game".
//
// THE ESCAPE HATCHES
// ESC and the function keys are never blocked, so the menu is always reachable
// and a player can always quit. On top of that, a continuous hold longer than
// hold_timeout_ms releases the gate and logs loudly -- if the state detection is
// ever wrong, the player gets their game back instead of being locked out. That
// valve can misfire the other way (a remote player who really does think for a
// full minute), which is the right way round: a lockout has no recourse, a
// stray click does.

#include "camp_ask.h"
#include "prop_ask.h"
#include "hamlet_mirror.h"
#include "game_state.h"
#include "net.h"
#include "input_gate.h"

#include <windows.h>
#include <cstring>
#include "iat.h"

#include "battle_probe.h"
#include "log.h"
#include "remote.h"
#include "sync_barrier.h"
#include "overlay.h"
#include "hero_say.h"

namespace ddc {
namespace {

// SDL2 event types. Hardcoded rather than pulled from SDL headers, which the
// mod does not otherwise need; these values are ABI-stable across SDL2.
constexpr unsigned kSdlKeyDown              = 0x300;
constexpr unsigned kSdlKeyUp                = 0x301;
constexpr unsigned kSdlMouseButtonDown      = 0x401;
constexpr unsigned kSdlMouseButtonUp        = 0x402;
constexpr unsigned kSdlMouseWheel           = 0x403;
constexpr unsigned kSdlControllerButtonDown = 0x651;
constexpr unsigned kSdlControllerButtonUp   = 0x652;

// SDL_KeyboardEvent: type, timestamp, windowID, state, repeat, pad, pad, then
// SDL_Keysym { scancode, sym, mod, unused } -- so sym sits at +20.
constexpr size_t kKeyEventSymOffset = 20;
// SDL_MouseButtonEvent: type, timestamp, windowID, which, then button.
constexpr size_t kMouseEventButtonOffset = 16;
constexpr int kSdlkEscape = 27;
constexpr int kSdlkF1     = 0x4000003A;   // SDLK_SCANCODE_MASK | SDL_SCANCODE_F1
constexpr int kSdlkF12    = 0x40000045;
constexpr int kSdlkF8     = 0x40000041;   // auto-battle on/off (either side)
constexpr int kSdlkF9     = 0x40000042;   // SDLK_SCANCODE_MASK | SDL_SCANCODE_F9
constexpr int kSdlkF10    = 0x40000043;   // releases the guest's input, see below

using PollEventFn = int (*)(void*);
PollEventFn g_original = nullptr;

// A press and its release must be decided TOGETHER.
//
// The gate's answer can change between them -- a turn ends mid-click -- and
// splitting a pair is worse than either answer on its own: pass the DOWN and
// swallow the UP and the game still believes the button is held, which is a
// stuck mouse; swallow the DOWN and pass the UP and it sees a release it never
// saw pressed. Either one produces exactly the sort of glitchy, half-registered
// UI behaviour that is miserable to diagnose from a bug report.
//
// So the decision is made on the press and REMEMBERED for the release.
unsigned g_passed_buttons = 0;          // bit N = button N's press was let through
int g_passed_keys[16] = {};
int g_passed_key_count = 0;
constexpr size_t kEventBytes = 56;      // sizeof(SDL_Event)
unsigned char g_key_press[16][kEventBytes] = {};   // the press itself, to make its release from
unsigned char g_left_press[kEventBytes] = {};

void RememberKey(int sym, const void* press) {
    for (int i = 0; i < g_passed_key_count; ++i) {
        if (g_passed_keys[i] == sym) return;
    }
    if (g_passed_key_count < static_cast<int>(sizeof(g_passed_keys) / sizeof(int))) {
        memcpy(g_key_press[g_passed_key_count], press, kEventBytes);
    }
    if (g_passed_key_count < static_cast<int>(sizeof(g_passed_keys) / sizeof(int))) {
        g_passed_keys[g_passed_key_count++] = sym;
    }
}

// Was this key's press let through? Consumes the record.
bool TakeKey(int sym) {
    for (int i = 0; i < g_passed_key_count; ++i) {
        if (g_passed_keys[i] != sym) continue;
        g_passed_keys[i] = g_passed_keys[--g_passed_key_count];
        memcpy(g_key_press[i], g_key_press[g_passed_key_count], kEventBytes);
        return true;
    }
    return false;
}

bool g_installed = false;
unsigned long g_blocked = 0;
unsigned long g_overlay_ate = 0;
bool g_holding = false;
DWORD g_hold_started = 0;       // for the log only; nothing is decided by it

// WHERE THE GAME WAS when a release began. A release -- the menu, or "let me
// click" -- ends when the player ends it or when the game moves on (a fight
// starts or ends, the game changes screen). It used to end after 60 or 120
// seconds, in the middle of whatever the player was doing.
int g_release_state = 0;
bool g_release_battle = false;
void NoteReleasePoint() {
    g_release_state = CurrentGameState();
    g_release_battle = BattleIsLive();
}
bool GameMovedOnSinceRelease() {
    return CurrentGameState() != g_release_state || BattleIsLive() != g_release_battle;
}

// A DELIBERATE RELEASE, for the game's own screens.
//
// Follower mode exists so the guest cannot walk off, spring traps or open
// curios on its own. But the game asks the guest to click things that are not
// behind Escape -- the quest-complete screen's "keep adventuring" is the one
// that stopped a session dead -- and guessing at each panel's internals to
// whitelist it is a long road with a wrong turn in it. So the player can simply
// say "let me click", for a while, and the hold resumes on its own.
bool g_released = false;

void ReleaseGuestInputImpl() {
    // A player waiting on somebody who is loading decides for themselves when
    // to stop waiting: that hold has no limit of its own.
    if (BarrierHolding()) {
        BarrierStopWaiting();
        return;
    }
    g_released = !g_released;
    NoteReleasePoint();
    Logf("input gate: guest input %s%s", g_released ? "RELEASED by the player" : "held again",
         g_released ? " -- until F10 or the panel button is pressed again, or the next "
                      "fight or screen" : "");
}

// Never blocked: the player must always be able to reach the menu and quit.
bool IsAlwaysAllowedKey(const void* ev) {
    int sym = 0;
    memcpy(&sym, static_cast<const char*>(ev) + kKeyEventSymOffset, sizeof(sym));
    if (sym == kSdlkEscape) return true;
    if (sym >= kSdlkF1 && sym <= kSdlkF12) return true;
    return false;
}

// THE GUEST'S OWN LOAD-IN.
//
// The host already gets a hold while the guest reloads (the sync barrier). The
// guest had none while IT was loading, and clicks and menu presses during that
// stretch caused odd behaviour -- the game is bouncing through the front end and
// into a campaign on its own, and input aimed at a screen that is about to be
// replaced lands somewhere unintended.
//
// THE FRONT END IS DELIBERATELY NOT HELD. States 21-24 are where the guest may
// still have to click to enter the game, so they keep their input; only the load
// pipeline proper is held.
bool g_load_hold = false;
DWORD g_load_started = 0;

bool GuestLoadingNow() {
    if (CurrentRole() != Role::Guest) return false;
    if (!NetPeerConnected()) return false;
    switch (CurrentGameState()) {
    // THE FRONT END, and only the front end. This is where the join drives the
    // game through the menus by itself, and where a stray click or menu press
    // lands on a screen that is about to be replaced.
    case 21:
    case 22:   // as_fe_flow_start
    case 23:   // as_fe_flow_update
    case 24:   // as_fe_flow_finish
        return true;
    default:
        // NOT the loading pipeline. The first version held states 1/2/6/7/25,
        // which included as_loading_screen_wait (25) -- the "Press [SPACE] or
        // [CLICK] to Continue" screen. That is the one place the guest MUST be
        // able to click, and the hold sat on it for 42 seconds.
        return false;
    }
}

// Ticks the hold and says whether it is on. Called every frame by the banner,
// which is what keeps the transitions logged even when no input arrives.
bool GuestLoadHoldingImpl() {
    const bool now = GuestLoadingNow();
    if (now && !g_load_hold) {
        g_load_hold = true;
        g_load_started = GetTickCount();
        Logf("input gate: guest is at the main menu and the join is driving it -- "
             "input is held here so a stray click cannot land on a screen that is "
             "about to be replaced (the loading screen is NOT held: its "
             "click-to-continue has to work)");
    } else if (!now && g_load_hold) {
        g_load_hold = false;
        Logf("input gate: guest has left the main menu after %lums -- input is back",
             GetTickCount() - g_load_started);
    }
    return now;
}

int GuestLoadHoldSecondsImpl() {
    if (!g_load_hold) return 0;
    return static_cast<int>((GetTickCount() - g_load_started) / 1000);
}

bool GuestInputReleasedImpl() {
    return g_released && !GameMovedOnSinceRelease();
}

bool IsCommittingInput(unsigned type, const void* ev) {
    switch (type) {
    case kSdlMouseButtonDown:
    case kSdlMouseButtonUp:
    case kSdlMouseWheel:
    case kSdlControllerButtonDown:
    case kSdlControllerButtonUp:
        return true;
    case kSdlKeyDown:
    case kSdlKeyUp:
        return !IsAlwaysAllowedKey(ev);
    default:
        return false;   // motion, window, quit, text -- always pass
    }
}

// A guest being carried along by the host: in the dungeon outside a fight, or in
// the Hamlet, and the player has not taken its input back (F10).
bool GuestFollowingImpl() {
    return !g_released && CurrentRole() == Role::Guest && NetPeerConnected() &&
           ((CurrentGameState() == 8 && !BattleIsLive()) || CurrentGameState() == 19);
}

// Updates the hold state and says whether input should be dropped right now.
bool ShouldBlock() {
    // A SECOND REASON TO HOLD: the other side is still loading.
    //
    // The turn gate below stops a player acting on someone else's turn. This
    // stops both players acting while the two halves of the game are not in the
    // same place -- the host walked on during a re-sync and entered a fight the
    // guest never saw, and they ended up in one battle with different surprise
    // state. That cannot be repaired afterwards, so it is prevented here.
    //
    // The barrier releases itself on arrival, timeout, or disconnect; it is
    // never the thing that takes a game away permanently.
    if (BarrierHolding()) return true;

    // FOLLOWER MODE. Outside fights the guest is carried along by the host; a
    // click in its window opened a curio on the guest only and made a hero bleed
    // there and nowhere else. In the dungeon, with no fight running, the guest's
    // game gets no clicks or keys at all (Escape and the F-keys still pass).
    // The player asked for their input back (F10 or the panel).
    if (g_released) {
        if (!GameMovedOnSinceRelease()) return false;
        g_released = false;
        Logf("input gate: the game has moved on since the release -- the guest follows "
             "the host again");
    }

    // Still loading in: hold everything. After the F10 rescue above, so a
    // player is never stuck, and before the game-menu exception below, so
    // Escape cannot be used to get around it.
    if (GuestLoadHoldingImpl()) return true;

    // The game menu is up (the engine's own show / hide, hamlet_mirror.h): let it
    // be used -- Options, Return to Main Menu. Its clicks reach only the menu.
    if (GameMenuOpen()) return false;

    // THE HAMLET TOO (state 19, the players' rule of 2026-10-09: a guest acts only
    // in a fight, only on its own units; the host runs the town). Whatever a guest
    // did in its own copy of the Hamlet was thrown away at the next embark anyway.
    if (CurrentRole() == Role::Guest && NetPeerConnected() &&
        ((CurrentGameState() == 8 && !BattleIsLive()) || CurrentGameState() == 19)) {
        static bool said = false;
        if (!said) {
            said = true;
            Logf("input gate: guest is following the host -- its input is held in the "
                 "dungeon outside fights and in the Hamlet (F10 lets it click)");
        }
        return true;
    }

    const bool remote_turn = (CurrentTurnInput() == TurnInput::Remote);

    if (!remote_turn) {
        if (g_holding) {
            const DWORD held = GetTickCount() - g_hold_started;
            Logf("input gate: released after %lums (%lu event(s) blocked in total)",
                 held, g_blocked);
            g_holding = false;
        }
        return false;
    }

    // NOBODY TO WAIT FOR: the connection is gone, so the turn is this machine's
    // to play (the turn gate decides it here for the same reason).
    if (!NetPeerConnected()) return false;

    if (!g_holding) {
        g_holding = true;
        g_hold_started = GetTickCount();
        Logf("input gate: HOLDING -- this turn belongs to another player");
    }
    // For as long as it is their turn. There was a 60 s "safety valve" here that
    // handed the input back whatever the other player was doing; a turn in this
    // game may take minutes, and whose turn it is is known, not timed.
    return true;
}

// A held guest's left press on something it may ask the host for: its heroes' camping
// skills, a trap or curio within reach, an item in the pack.
bool CampPress(const void* event) {
    if (BarrierHolding() || GuestLoadHoldingImpl()) return false;
    unsigned char btn = 0;
    int x = 0, y = 0;
    memcpy(&btn, static_cast<const char*>(event) + kMouseEventButtonOffset, 1);
    memcpy(&x, static_cast<const char*>(event) + 20, 4);
    memcpy(&y, static_cast<const char*>(event) + 24, 4);
    return (btn == 1 && (CampClickAllowed(x, y) || PropClickAllowed(x, y))) || (btn == 3 && PackClickAllowed(x, y));
}

// A left press the gate stopped: say why, once per reason and turn (hero_say.h).
// Not while loading or held for a player who is loading -- banners say those.
void SayWhyBlocked() {
    if (BarrierHolding() || GuestLoadHoldingImpl()) {
        LogV("input gate: a click was held back -- %s", BarrierHolding() ? "a player is loading" : "the join is running");
        return;
    }
    if (GuestFollowingImpl()) SayWhyIgnored(kIgnoredFollowing);
    else if (CurrentTurnInput() == TurnInput::Remote) SayWhyIgnored(kIgnoredOthersTurn);
}

// A HOST WHO IS WALKING WHEN THE HOLD BEGINS. The hold drops new presses only; the key (or the
// mouse button) already down kept the party walking while everybody waited. So the game gets
// the release now, one per call; the player's own release later finds its press gone.
bool LetGoForBarrier(void* event) {
    if (!g_passed_key_count && !(g_passed_buttons & (1u << 1))) return false;
    if (CurrentRole() != Role::Host || CurrentGameState() != 8 || BattleIsLive() || !BarrierHolding()) return false;
    unsigned type = kSdlKeyUp;
    size_t state_at = 12;                          // SDL_KeyboardEvent.state
    if (g_passed_key_count) {
        memcpy(event, g_key_press[--g_passed_key_count], kEventBytes);
    } else {
        memcpy(event, g_left_press, kEventBytes);
        g_passed_buttons &= ~(1u << 1);
        type = kSdlMouseButtonUp;
        state_at = 17;                             // SDL_MouseButtonEvent.state
    }
    memcpy(event, &type, sizeof(type));
    static_cast<char*>(event)[state_at] = 0;
    Logf("input gate: a player is loading in -- the party stops walking");
    return true;
}

int HookPollEvent(void* event) {
    if (!g_original) return 0;
    if (event && LetGoForBarrier(event)) return 1;

    // A scripted click comes first, ahead of the real queue.
    //
    // This is the last point before the game reads an event; window messages posted to the SDL
    // window do nothing at all. It deliberately sits ABOVE the co-op hold below -- the hold exists
    // to stop a player acting out of turn, and a test script driving the session is not that
    // player.
    //
    // THROUGH THE PANEL FIRST, exactly as a real event goes: one that skipped OverlayHandleEvent
    // would reach the game and never the mod's own UI.
    //
    // EXCEPT THE HOST'S HAMLET INPUT. It is the host's click on the host's screen, replayed for the
    // game underneath: a co-op panel that happens to cover that spot on this screen must not take
    // it.
    if (event && RemoteNextEvent(event)) {
        if (RemoteLastWasMirrorOnly()) {      // "mclick" (tests only)
            HamletMirrorHostEvent(event);
            return HookPollEvent(event);
        }
        // A "gclick" (tests only) is judged as a player's click would be.
        static bool gated_press_blocked = false, gated_left = false;
        if (RemoteLastWasGated()) {
            unsigned type = 0;
            memcpy(&type, event, sizeof(type));
            bool drop = false;
            if (type == kSdlMouseButtonDown) {
                gated_press_blocked = ShouldBlock() && !CampPress(event);
                if (gated_press_blocked) SayWhyBlocked(); else ClickAccepted();
                drop = gated_press_blocked;
                if (!drop && static_cast<unsigned char*>(event)[kMouseEventButtonOffset] == 1) {
                    g_passed_buttons |= 1u << 1;
                    memcpy(g_left_press, event, kEventBytes);
                    gated_left = true;
                }
            } else if (type == kSdlMouseButtonUp) {
                drop = gated_press_blocked;
                gated_press_blocked = false;
                if (gated_left && static_cast<unsigned char*>(event)[kMouseEventButtonOffset] == 1) {
                    drop = !(g_passed_buttons & (1u << 1));     // the hold let go of it already
                    g_passed_buttons &= ~(1u << 1);
                    gated_left = false;
                }
            } else if (type == kSdlKeyDown || type == kSdlKeyUp) {
                int sym = 0;
                memcpy(&sym, static_cast<char*>(event) + kKeyEventSymOffset, sizeof(sym));
                drop = type == kSdlKeyDown ? ShouldBlock() : !TakeKey(sym);
                if (type == kSdlKeyDown && !drop) RememberKey(sym, event);
            }
            if (drop) {
                ++g_blocked;
                return HookPollEvent(event);   // read on: the real queue, or the next step
            }
        }
        if (RemoteLastWasMirror() || !OverlayHandleEvent(event)) {
            HamletMirrorHostEvent(event);    // a scripted host (the harness) counts too
            return 1;
        }
        ++g_overlay_ate;             // the panel used it; read the real queue instead
    }

    // Drain rather than return 0 on a blocked event: returning 0 would tell the
    // game the queue is empty and leave real events (window, quit) sitting in it
    // until the next frame.
    for (;;) {
        const int r = g_original(event);
        if (r == 0 || !event) return r;

        // The panel gets first refusal on every event.
        //
        // Reusing this hook rather than adding a second input path means the one
        // place that already decides who an input belongs to also decides
        // whether the UI wanted it -- there is no second copy to keep in step.
        if (OverlayHandleEvent(event)) {
            ++g_overlay_ate;
            continue;                      // the panel used it; the game must not
        }

        unsigned type = 0;
        memcpy(&type, event, sizeof(type));
        RemoteNoteEvent(event);

        // A FOLLOWING GUEST'S ESCAPE IS NOT ITS OWN (2026-10-23, hand test).
        // Escape opened the guest's game menu and the gate then GUESSED the menu
        // stayed open until the next Escape, passing every click meanwhile. In the
        // Hamlet Escape also closes buildings and the menu can be shut by a click,
        // so the guess was wrong: the guest walked into the Blacksmith on its own,
        // and the host's next Escape landed on the guest's still-open menu and sent
        // it to the main menu. While the guest follows, its screen is the host's
        // (the host's Escapes arrive through the mirror); its way out is the
        // panel's "Leave to main menu", which needs no game menu. Unless the game
        // menu IS up (it should not be; the screen check says so): then Escape is
        // how the player closes it.
        if ((type == kSdlKeyDown || type == kSdlKeyUp) && GuestFollowingImpl() &&
            !GameMenuOpen()) {
            int sym = 0;
            memcpy(&sym, static_cast<char*>(event) + kKeyEventSymOffset, sizeof(sym));
            if (sym == kSdlkEscape) {
                static bool said = false;
                if (!said && type == kSdlKeyDown) {
                    said = true;
                    Logf("input gate: Escape is the host's while you follow it -- to leave, "
                         "open the panel (F9) and press \"Leave to main menu\"");
                }
                continue;
            }
        }

        // F9 toggles the panel and is never passed on.
        if (type == kSdlKeyDown) {
            int sym = 0;
            memcpy(&sym, static_cast<char*>(event) + kKeyEventSymOffset, sizeof(sym));
            if (sym == kSdlkF8) { ToggleAutoBattle(); continue; }
            if (sym == kSdlkF9) { OverlayToggle(); continue; }
            if (sym == kSdlkF10) { ReleaseGuestInputImpl(); continue; }
            // THE GAME MENU'S CLICKS PASS WHILE IT IS UP (ShouldBlock), and whether it
            // is up is the engine's own state now. It used to be guessed here by
            // flipping a flag on every Escape -- wrong as soon as an Escape closed a
            // building or a click closed the menu.
        }

        // The host's Hamlet goes to the guests as it is used (hamlet_mirror.h).
        HamletMirrorHostEvent(event);

        if (!IsCommittingInput(type, event)) return r;

        // A release inherits its press's verdict, so a pair is never split.
        if (type == kSdlMouseButtonUp) {
            unsigned char btn = 0;
            memcpy(&btn, static_cast<char*>(event) + kMouseEventButtonOffset, 1);
            const unsigned bit = 1u << (btn & 31);
            if (g_passed_buttons & bit) {
                g_passed_buttons &= ~bit;
                return r;                     // its press got through; so does this
            }
            ++g_blocked;
            continue;
        }
        if (type == kSdlKeyUp) {
            int sym = 0;
            memcpy(&sym, static_cast<char*>(event) + kKeyEventSymOffset, sizeof(sym));
            if (TakeKey(sym)) return r;
            ++g_blocked;
            continue;
        }

        const bool block = ShouldBlock() && !(type == kSdlMouseButtonDown && CampPress(event));

        // SAY WHY (hero_say.h): a left press the player made that was ignored.
        if (type == kSdlMouseButtonDown) {
            unsigned char btn = 0;
            memcpy(&btn, static_cast<char*>(event) + kMouseEventButtonOffset, 1);
            if (btn == 1 && !block) ClickAccepted();
            else if (btn == 1) SayWhyBlocked();
        }

        if (!block) {
            // Record the press so its release is treated the same way, even if
            // the turn changes hands in between.
            if (type == kSdlMouseButtonDown) {
                unsigned char btn = 0;
                memcpy(&btn, static_cast<char*>(event) + kMouseEventButtonOffset, 1);
                g_passed_buttons |= 1u << (btn & 31);
                if (btn == 1) memcpy(g_left_press, event, kEventBytes);
            } else if (type == kSdlKeyDown) {
                int sym = 0;
                memcpy(&sym, static_cast<char*>(event) + kKeyEventSymOffset, sizeof(sym));
                RememberKey(sym, event);
            }
            return r;
        }

        ++g_blocked;
        // A hold that never releases would otherwise leave no record of how
        // much it swallowed, because the total is only written on release.
        if ((g_blocked % 25) == 0) {
            Logf("input gate: %lu event(s) blocked so far (still holding)", g_blocked);
        }
    }
}


} // namespace

void InstallInputGate() {
    if (g_installed) return;

    void* prev = PatchIat(GetModuleHandleA(nullptr), "SDL2.dll", "SDL_PollEvent",
                          reinterpret_cast<void*>(&HookPollEvent));
    if (!prev) {
        Logf("input gate: SDL_PollEvent not found in the IAT -- gate NOT installed");
        return;
    }
    g_original = reinterpret_cast<PollEventFn>(prev);
    g_installed = true;
    Logf("input gate ON  (held for as long as a turn is another player's)");
}

unsigned long InputGateBlocked() { return g_blocked; }

// The release itself lives in the anonymous namespace, next to the state it
// owns and the event hook that calls it on F10; this is the panel's door to it.
void ReleaseGuestInput() { ReleaseGuestInputImpl(); }

bool GuestLoadHolding() { return GuestLoadHoldingImpl(); }

int GuestLoadHoldSeconds() { return GuestLoadHoldSecondsImpl(); }
bool GuestInputReleased() { return GuestInputReleasedImpl(); }
bool InputGateHolding() { return g_holding; }

} // namespace ddc
