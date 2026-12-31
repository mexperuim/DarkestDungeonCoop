// hero_say.cpp -- see hero_say.h.

#include "hero_say.h"

#include <windows.h>
#include <cstdio>
#include <cstring>

#include "mem.h"
#include "dd_offsets.h"
#include "game_state.h"
#include "hover_probe.h"
#include "log.h"
#include "seats.h"
#include "window_label.h"

namespace ddc {
using namespace off;   // dd_offsets.h
namespace {

using BarkFn = float (*)(uintptr_t display, uintptr_t actor, const char* key, char skip_check,
                         char p5, const void* params);
using InsertGetFn = char* (*)(uintptr_t map, const unsigned* hash);

bool g_turn_bark = true;
bool g_turn_flash = true;
char g_ini[MAX_PATH] = {};

uintptr_t Base() { return reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)); }

// The localized-string map's hash of a key (the game's own: FUN_14043c770).
unsigned KeyHash(const char* key) {
    unsigned h = 0;
    for (const unsigned char* c = reinterpret_cast<const unsigned char*>(key); *c; ++c) {
        h = h * 0x35 + *c;
    }
    return h;
}

// Put the text in the game's string map under the key, as the game itself does
// for a key it cannot find. Each time: a language change rebuilds the map.
bool Register(const char* key, const char* text) {
    char* slot = nullptr;
    const unsigned hash = KeyHash(key);
    __try {
        slot = reinterpret_cast<InsertGetFn>(Base() + off::kStrings_InsertGet)(
            Base() + off::kGlobal_StringMap, &hash);
        if (slot) strncpy_s(slot, 0x200, text, _TRUNCATE);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return slot != nullptr;
}

float CallBark(uintptr_t display, uintptr_t actor, const char* key) {
    // The game's own callers hand over a block it copies whole (0x44 bytes) and
    // set only byte 4; zero is what an unused block reads as.
    alignas(16) unsigned char params[0x50] = {};
    __try {
        return reinterpret_cast<BarkFn>(Base() + off::kRaidDisplay_Bark)(display, actor, key, 1, 1,
                                                                         params);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1.0f;
    }
}

uintptr_t g_turn_actor = 0;
uint8_t g_turn_seat = kNoSeat;
unsigned g_turn_key = 0;
unsigned g_said_key = 0;       // the reason+turn last said; 0 after an accepted click

uintptr_t ReadPtr(uintptr_t at) {
    uintptr_t v = 0;
    return SafeRead(at, &v) ? v : 0;
}

// The party's first hero, from the Raid (Raid+8..+0x10 is the party's vector of
// hero pointers, as the engine's own buff update walks it). Never the game's
// "pick a party member" routine: that may roll the shared dice.
uintptr_t FirstPartyHero() {
    const uintptr_t raid = ReadPtr(Base() + off::kGlobal_Raid);
    if (!raid) return 0;
    const uintptr_t b = ReadPtr(raid + kRaid_PartyBegin), e = ReadPtr(raid + kRaid_PartyEnd);
    if (!b || e <= b || e - b > 8 * sizeof(uintptr_t)) return 0;
    return ReadPtr(b);
}

void WriteSetting(const char* key, bool on) {
    if (g_ini[0]) WritePrivateProfileStringA("ui", key, on ? "1" : "0", g_ini);
}

}  // namespace

bool ActorSay(uintptr_t actor, const char* key, const char* text) {
    const uintptr_t display = RaidDisplayPtr();
    if (!actor || !display || CurrentGameState() != 8) return false;   // 8: raid_update
    if (!Register(key, text)) {
        Logf("say: the game's string table could not take \"%s\" -- no speech bubble", key);
        return false;
    }
    const float shown = CallBark(display, actor, key);
    if (shown < 0.0f) {
        Logf("say: the game's speech bubble failed for \"%s\" -- none shown", key);
        return false;
    }
    if (shown > 0.0f) LogV("say: \"%s\" shown for %.1f s", text, shown);
    else LogV("say: the game declined \"%s\" (a dead or busy unit)", text);
    return shown > 0.0f;
}

void TurnAlert(uintptr_t actor, unsigned turn_key) {
    static unsigned last = 0;
    if (turn_key == last) return;     // the same turn's second selection state
    last = turn_key;
    if (g_turn_bark) ActorSay(actor, "ddcoop_your_turn", "Your turn!");
    if (g_turn_flash) {
        const HWND w = static_cast<HWND>(GameWindowHandle());
        if (w && GetForegroundWindow() != w) {
            FLASHWINFO f{};
            f.cbSize = sizeof(f);
            f.hwnd = w;
            f.dwFlags = FLASHW_TRAY | FLASHW_TIMERNOFG;   // until the game is in front
            FlashWindowEx(&f);
        }
    }
}

void NoteTurn(uintptr_t actor, uint8_t seat, unsigned turn_key) {
    g_turn_actor = actor;
    g_turn_seat = seat;
    g_turn_key = turn_key;
}

void SayWhyIgnored(IgnoredWhy why) {
    if (CurrentGameState() != 8) return;
    const unsigned key = why == kIgnoredOthersTurn ? g_turn_key * 4u + 1u : static_cast<unsigned>(why);
    if (key == g_said_key) return;
    g_said_key = key;
    char text[96] = {};
    uintptr_t who = 0;
    if (why == kIgnoredOthersTurn) {
        who = g_turn_actor;
        if (g_turn_seat == kGameSeat) {
            strcpy_s(text, "The game plays me.");
        } else {
            sprintf_s(text, "%s moves me.", PlayerName(g_turn_seat == kNoSeat ? 0 : g_turn_seat));
        }
    } else {
        who = FirstPartyHero();
        strcpy_s(text, why == kIgnoredLeaving ? "The host takes us home."
                                              : "The host leads outside of fights.");
    }
    if (who) ActorSay(who, "ddcoop_click_ignored", text);
}

void ClickAccepted() { g_said_key = 0; }

void LoadTurnAlertSettings(const char* ini) {
    strncpy_s(g_ini, ini ? ini : "", _TRUNCATE);
    if (!g_ini[0]) return;
    g_turn_bark = GetPrivateProfileIntA("ui", "turn_bark", 1, g_ini) != 0;
    g_turn_flash = GetPrivateProfileIntA("ui", "turn_flash", 1, g_ini) != 0;
}

bool TurnBarkOn() { return g_turn_bark; }
bool TurnFlashOn() { return g_turn_flash; }
void SetTurnBark(bool on) { g_turn_bark = on; WriteSetting("turn_bark", on); }
void SetTurnFlash(bool on) { g_turn_flash = on; WriteSetting("turn_flash", on); }

}  // namespace ddc
