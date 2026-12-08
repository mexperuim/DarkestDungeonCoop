// retreat_probe.cpp -- why the retreat button is, or is not, on the screen.
//
// THE REPORT. "Retreating didn't even enable." Retreat is how a party survives a
// fight that has turned, so a co-op game that silently removes it costs heroes
// permanently -- and nothing in this mod touches retreat at all, which means the
// cause is either the game's own rules for that quest or something we do to the
// battle without meaning to.
//
// WHAT IT FOUND, and what it now does. Nothing hides the button: the host
// pressed retreat, Battle::CampaignPartyRetreat ran, and the guest logged
// neither -- retreat simply is not synced, so one game left a fight the other
// was still fighting. The host now announces the retreat and the guest performs
// the engine's own CampaignPartyRetreat to follow it out.
//
// WHY A PROBE RATHER THAN A FIX, for the gate reporting below. RaidUI::Panel::QuestInfo::ShowRetreatButton
// hides the button behind FIVE separate early returns. Guessing which one fired
// and "fixing" it would mean writing to a field the engine owns, on a hunch --
// the exact move that has crashed this game before. So this reads the five
// values and reports them, changes nothing, and lets the log say which gate is
// the one.
//
// ADDRESSES FROM RTTI, NOT FROM THE LEAKED TABLE. Each of these functions
// declares a lambda whose _Func_impl_no_alloc vtable names its enclosing
// function, and the code that references that vtable IS the function. That is a
// fact about THIS binary. (The leaked table was wrong about a neighbouring
// function by 0x4000 bytes, so it gets no vote.)
//
// ONLY FUNCTIONS WHOSE ARITY RTTI STATES. A detour that forwards four register
// arguments is safe whatever the real arity, but a function with arguments on
// the STACK would read them out of our frame instead of the caller's. So the
// hooks here are limited to the ones RTTI shows taking at most two:
//
//     ShowRetreatButton     AEAAXM@Z    void(float)   -> this + xmm1
//     AttemptBattleRetreat  QEAAXXZ     void()        -> this
//     CampaignPartyRetreat  AEAAXXZ     void()        -> this
//
// Battle::MultiplayerPartyRetreat is deliberately NOT hooked: QEAAX_N0000@Z is
// void(bool,bool,bool,bool,bool), which puts arguments on the stack.

#include "retreat_probe.h"
#include "ini_gate.h"

#include <windows.h>
#include <cstdio>

#include "../../third_party/minhook/include/MinHook.h"
#include "battle_probe.h"
#include "controller.h"
#include "log.h"
#include "net.h"
#include "resolve.h"
#include "dd_offsets.h"
#include "guid_map.h"
#include "movement.h"

namespace ddc {
namespace {

// The battle's own retreat bookkeeping. AttemptBattleRetreat (0x7499A0) rolls from
// the stream at Battle+0x2F0 (its state at +0x08, as every stream's) against a chance
// that grows with the failed attempts counted at Battle+0x208.
constexpr ptrdiff_t kBattle_RetreatFails = 0x208;
constexpr ptrdiff_t kBattle_RetreatStream = 0x2F0;
constexpr ptrdiff_t kStreamState = 0x08;

bool SafeReadInt(uintptr_t addr, int* out) {
    __try {
        *out = *reinterpret_cast<volatile int*>(addr);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

constexpr ptrdiff_t kShowRetreatButton    = 0x74B430;
constexpr ptrdiff_t kAttemptBattleRetreat = 0x7499A0;
constexpr ptrdiff_t kCampaignPartyRetreat = 0x5A92D0;

// The globals ShowRetreatButton reads. DAT_141179a08 is the Raid/Darkest object
// every gate hangs off; DAT_142a5f878 is the quest type compared against.
constexpr ptrdiff_t kGlobal_Raid          = 0x118E2C8;
constexpr ptrdiff_t kGlobal_BlockingQuest = 0x2A71238;

// Field offsets on that object, read straight out of the decompile.
constexpr ptrdiff_t kRaid_Quest    = 0x52C0;   // -> quest object
constexpr ptrdiff_t kQuest_Flag104 = 0x104;    // char
constexpr ptrdiff_t kQuest_Type40  = 0x40;     // int
constexpr ptrdiff_t kRaid_4B20     = 0x4B20;   // int
constexpr ptrdiff_t kRaid_5118     = 0x5118;   // int
constexpr ptrdiff_t kRaid_563C     = 0x563C;   // char

using ShowFn    = void (*)(uintptr_t panel, float f);
using AttemptFn = void (*)(uintptr_t panel);
using RetreatFn = void (*)(uintptr_t battle);

ShowFn    g_show_original    = nullptr;
AttemptFn g_attempt_original = nullptr;
RetreatFn g_campaign_original = nullptr;
uintptr_t g_base = 0;
bool g_active = false;

bool Read(uintptr_t at, void* out, size_t n) {
    if (!at) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<void*>(at), &mbi, sizeof(mbi))) return false;
    if (mbi.State != MEM_COMMIT) return false;
    const DWORD ok = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                     PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    if (!(mbi.Protect & ok) || (mbi.Protect & PAGE_GUARD)) return false;
    __try {
        memcpy(out, reinterpret_cast<const void*>(at), n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Called every frame while the panel is up, so it reports only when the answer
// CHANGES. A probe that writes a line per frame is a probe nobody reads.
void ReportGates() {
    uintptr_t raid = 0;
    if (!Read(g_base + kGlobal_Raid, &raid, sizeof(raid)) || !raid) return;

    uintptr_t quest = 0;
    Read(raid + kRaid_Quest, &quest, sizeof(quest));
    char quest_flag = 0;
    int quest_type = 0, blocking_type = -1;
    Read(quest + kQuest_Flag104, &quest_flag, 1);
    Read(quest + kQuest_Type40, &quest_type, sizeof(quest_type));
    Read(g_base + kGlobal_BlockingQuest, &blocking_type, sizeof(blocking_type));

    int r4b20 = 0, r5118 = 0;
    char r563c = 0;
    Read(raid + kRaid_4B20, &r4b20, sizeof(r4b20));
    Read(raid + kRaid_5118, &r5118, sizeof(r5118));
    Read(raid + kRaid_563C, &r563c, 1);

    // Which gate hides the button, in the order the function tests them.
    //
    // Raid+0x4B20 IS NOT A FLAG. It climbs by one every frame -- a counter, and
    // the live log proved it (18, 19, 20 ...). It was in the change signature,
    // so "log only when the answer changes" logged EVERY FRAME: 736 lines in one
    // fight, synchronous file writes inside the render path on both machines.
    // It is read for the record and deliberately excluded from both the verdict
    // and the signature. The same goes for the quest fields, which read as
    // garbage in play (type = -1545023532) and so are reported, not trusted.
    const char* verdict = "the button should be SHOWN";
    if (r5118 != 0) {
        verdict = "HIDDEN by gate 4: Raid+0x5118 is not zero";
    } else if (r563c == 0) {
        verdict = "HIDDEN by gate 5: Raid+0x563C is zero";
    }

    // Only a change in the verdict is worth a line, and never more than one
    // every two seconds. A probe that can outrun the game it is watching is not
    // an instrument, it is a fault.
    static const char* last_verdict = nullptr;
    static DWORD last_at = 0;
    const DWORD now = GetTickCount();
    if (verdict == last_verdict && now - last_at < 2000) return;
    if (verdict == last_verdict) return;
    last_verdict = verdict;
    last_at = now;

    Logf("retreat: %s  [Raid+0x5118=%d, Raid+0x563C=%d; unverified: quest flag=%d "
         "type=%d vs %d, Raid+0x4B20=%d is a frame counter]  role=%s",
         verdict, r5118, static_cast<int>(r563c), static_cast<int>(quest_flag),
         quest_type, blocking_type, r4b20, RoleName(CurrentRole()));
}

bool g_gate_report = false;
int g_test_press = 0;          // [diag] test_retreat=2, read by RetreatTestOnHostTurn
void AttemptDetour(uintptr_t panel);

// Set when the host says it retreated; performed on the game's own thread by
// PollRetreatSync, never from inside the network read.
volatile bool g_peer_retreated = false;
bool g_replaying = false;

// THE HOST'S FAILED RETREAT, played here (2026-11-10).
//
// A failed roll spends the hero's turn. Tried and dropped, both ending in guest
// crashes on the next retreat (Darkest+0x607A72 / 0x731D87: the dungeon screen
// reading the turn's UI after the fight was gone):
//   - writing what the failure branch writes (fails +1, state = bs_after_turn):
//     the turn's UI never ended on the guest;
//   - running AttemptBattleRetreat on the guest's own panel: the panel's update
//     does not run on a turn the guest is not playing, so it never happened, and
//     the owner of that hero (still choosing a skill) crashed the same way.
// What every guest does now: at that hero's turn, the failure count becomes the
// host's, and the turn ends through the engine's own pass (Actor_MoveSkill to the
// rank it holds, sent nowhere) -- the normal turn end, UI and all.
struct PendingFail {
    bool on = false;
    uint32_t guid = 0;
    int dice = 0;
    int fails = 0;
};
PendingFail g_failed;

void ShowDetour(uintptr_t panel, float f) {
    if (g_gate_report) ReportGates();
    // [diag] test_retreat=2 (testing only): press RETREAT the way a player does, on
    // every host hero turn, from the retreat panel's own per-frame update -- the UI
    // context the real button is handled in. (Pressed from the frame loop instead,
    // a successful roll killed the host, 2026-11-10.) A failed roll spends the turn,
    // a success ends the fight: the two outcomes that must cross to the guests.
    if (g_test_press && CurrentRole() == Role::Host && CurrentTurnInput() == TurnInput::Local) {
        static unsigned last = 0;
        const unsigned who = CurrentActingGuid();
        if (who && who != last) {
            last = who;
            Logf("retreat: TEST -- pressing RETREAT on %u's turn", who);
            AttemptDetour(panel);
        }
    }
    if (g_show_original) g_show_original(panel, f);
}

void AttemptDetour(uintptr_t panel) {
    // RETREATING IS THE HOST'S CALL (the players' rule, 2026-10-09). A retreat can
    // fail, so a guest that tried one rolled for it alone: one party out of the
    // fight, the others still in it.
    if (CurrentRole() == Role::Guest && NetPeerConnected()) {
        Logf("retreat: a guest pressed RETREAT -- ignored; only the host can call a retreat");
        return;
    }
    Logf("retreat: the player pressed RETREAT (AttemptBattleRetreat) -- role=%s",
         RoleName(CurrentRole()));
    // Whose turn, and the battle's failure count, before the engine rolls: a count
    // one higher afterwards, with the fight still on, is a FAILED attempt.
    const unsigned who = CurrentActingGuid();
    const uintptr_t battle = CurrentBattle();
    int fails_before = -1;
    int dice = 0;
    if (battle) {
        SafeReadInt(battle + kBattle_RetreatFails, &fails_before);
        SafeReadInt(battle + kBattle_RetreatStream + kStreamState, &dice);
    }
    if (g_attempt_original) g_attempt_original(panel);
    int fails_after = -1;
    if (CurrentRole() == Role::Host && NetPeerConnected() && who && battle &&
        CurrentBattle() == battle && BattleIsLive() &&
        SafeReadInt(battle + kBattle_RetreatFails, &fails_after) && fails_before >= 0 &&
        fails_after == fails_before + 1) {
        RetreatFailedMsg m{};
        m.guid = who;
        m.dice = dice;
        m.fails = fails_before;
        SendRetreatFailed(m);
        Logf("retreat: the roll FAILED on %u's turn (failed attempts %d -> %d) -- telling the "
             "guests, so their games spend the same turn", who, fails_before, fails_after);
    }
}

void CampaignRetreatDetour(uintptr_t battle) {
    // THE HOST DECIDES, and says so. The guest's own copy of this call only
    // ever comes from us replaying it (through the trampoline, not this detour);
    // anything else that asks for one on a guest -- the test hero AI giving up a
    // lost fight was one -- is refused, and the host's retreat is what it follows.
    if (CurrentRole() == Role::Guest && NetPeerConnected() && !g_replaying) {
        Logf("retreat: this game tried to retreat on its own -- refused; a guest leaves a "
             "fight only when the host does");
        return;
    }
    if (CurrentRole() == Role::Host && NetPeerConnected() && !g_replaying) {
        PartyRetreatMsg m{};
        m.reason = 0;
        SendPartyRetreat(m);
        Logf("retreat: the party IS retreating -- telling the guest to do the same");
    } else {
        Logf("retreat: the party IS retreating (Battle::CampaignPartyRetreat) -- role=%s",
             RoleName(CurrentRole()));
    }
    if (g_campaign_original) g_campaign_original(battle);
}

bool HookOne(uintptr_t fn, void* detour, void** original, const char* what) {
    if (MH_CreateHook(reinterpret_cast<void*>(fn), detour, original) != MH_OK ||
        MH_EnableHook(reinterpret_cast<void*>(fn)) != MH_OK) {
        Logf("retreat probe: could not hook %s at %p", what, reinterpret_cast<void*>(fn));
        return false;
    }
    return true;
}

} // namespace

bool RetreatPartyNow(uintptr_t battle) {
    if (!g_campaign_original || !battle) return false;
    // Through the detour, so a host tells its guest exactly as it does when the
    // button is pressed.
    __try {
        CampaignRetreatDetour(battle);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("retreat: FAULTED while retreating on the hero AI's behalf");
        return false;
    }
}

// [diag] test_retreat=1 (testing only): once per session, on this player's
// first hero turn, retreat the way the hero AI does (RetreatPartyNow -> the
// engine's Battle::CampaignPartyRetreat through the hooked address), so the
// send path runs exactly as it does for the button. On a GUEST the expected
// result is the refusal: only the host can call a retreat.
bool g_test_retreated = false;   // this fight; cleared between fights (PollRetreatSync)

void RetreatTestOnHostTurn(uintptr_t battle) {
    static int want = -1;
    static bool done = false;
    if (want < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        want = static_cast<int>(DdcIniInt("diag", "test_retreat", 0, ini));
        if (want == 2) {
            g_test_press = 2;
            Logf("retreat: TEST -- this player presses RETREAT on every hero turn of its own");
        } else if (want) {
            Logf("retreat: TEST -- this player will try to retreat on its first hero turn");
        }
    }
    // Once per fight (was once per session): the crash came on the SECOND retreat
    // from the same room, 2026-11-10.
    (void)done;
    if (!want || want == 2 || g_test_retreated || CurrentRole() == Role::None || !battle) return;
    g_test_retreated = true;
    Logf("retreat: TEST -- retreating now");
    RetreatPartyNow(battle);
}

// A RETREAT IS FOR THE FIGHT THIS GAME IS IN WHEN IT ARRIVES (player report
// 2026-10-20: retreating from the Collector "tossed him to the main menu"). The
// flag used to wait for ANY live battle: a guest that was not in the fight the
// host left -- still being brought in, or never told of it -- kept it, and
// retreated from its NEXT fight on that fight's first frame. A fight this game
// is in, or is building (battle states 1-4: created, no screen transition yet),
// takes the retreat; with neither, the host's fight is not one this game will
// enter (a late tile fight is dropped once the host has left it, a fight sent
// as a save is sent after it ends), so the retreat is dropped and said so.
static bool InOrBuildingFight() {
    if (BattleIsLive()) return true;
    const int bs = OwnBattleState();
    return bs >= 1 && bs <= 4;
}

void OnPeerPartyRetreat(int /*reason*/) {
    if (CurrentRole() != Role::Guest) return;
    if (!InOrBuildingFight()) {
        Logf("retreat: the host retreated from a fight this game is not in -- nothing to "
             "retreat from here");
        return;
    }
    g_peer_retreated = true;
}

bool HostRetreatPending() { return g_peer_retreated; }

void OnPeerRetreatFailed(uint32_t guid, int dice, int fails) {
    if (CurrentRole() != Role::Guest) return;
    g_failed.guid = guid;
    g_failed.dice = dice;
    g_failed.fails = fails;
    g_failed.on = true;
}

// Played from the frame loop at that hero's turn, on every guest -- the one whose
// hero it is as well (the host can press Retreat on any hero's turn).
void PollRetreatFailed() {
    if (!g_failed.on) return;
    const uintptr_t battle = CurrentBattle();
    if (!battle || !BattleIsLive()) {
        if (InOrBuildingFight()) return;
        g_failed.on = false;
        Logf("retreat: this game's fight ended before the host's failed retreat was played -- "
             "dropped");
        return;
    }
    const uint32_t here = FromWireGuid(g_failed.guid);
    if (!here || CurrentActingGuid() != here) return;
    __try {
        *reinterpret_cast<volatile int*>(battle + kBattle_RetreatFails) = g_failed.fails + 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    if (!PassTurnHereOnly(here)) return;          // not choosing yet: the next frame
    g_failed.on = false;
    Logf("retreat: the host's retreat failed on %u's turn -- this game ends the same turn "
         "with the engine's pass (failed attempts now %d)", here, g_failed.fails + 1);
}

void PollRetreatSync() {
    if (!BattleIsLive()) g_test_retreated = false;
    PollRetreatFailed();
    if (!g_peer_retreated) return;
    if (!g_campaign_original) { g_peer_retreated = false; return; }

    // Only inside a live battle, and only on the game's own thread -- this runs
    // from the per-frame poll, not from the socket read, because it re-enters
    // the engine.
    const uintptr_t battle = CurrentBattle();
    if (!battle || !BattleIsLive()) {
        // Still being built: wait for it. Gone without going live: it ended
        // some other way, and the retreat goes with it.
        if (!InOrBuildingFight()) {
            g_peer_retreated = false;
            Logf("retreat: this game's fight ended before the host's retreat was played -- "
                 "dropped");
        }
        return;
    }

    g_peer_retreated = false;
    g_replaying = true;
    __try {
        NoteRetreatFollowed();
        g_campaign_original(battle);
        Logf("retreat: the host retreated, so this party retreats too");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("retreat: FAULTED while following the host out of the fight -- the two "
             "games are now in different scenes; press FIX DESYNC");
    }
    g_replaying = false;
}

bool InstallRetreatProbe(const Resolver& res, int enabled, int gate_report) {
    if (!enabled) return false;
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) {
        Logf("retreat probe: MH_Initialize failed (%d)", static_cast<int>(init));
        return false;
    }
    g_base = res.module_base();

    // THE GATE READER IS NOW OPT-IN. It hooks a function that runs every frame a
    // fight is on screen and reads several Raid fields each time, and it has
    // already answered its question: nothing hides the retreat button. The host
    // has crashed twice today with a read walking off a page boundary, and a
    // per-frame reader in the process running the real campaign is exactly the
    // sort of thing to remove when it is no longer earning its place.
    //
    // The retreat SYNC below is not affected -- that is gameplay, and the host
    // must keep it to tell the guest it retreated.
    void* o = nullptr;
    g_gate_report = gate_report != 0;
    // Always on since 2026-11-10: a guest plays the host's failed retreat from it.
    if (HookOne(g_base + kShowRetreatButton, reinterpret_cast<void*>(&ShowDetour), &o,
                "RaidUI::Panel::QuestInfo::ShowRetreatButton")) {
        g_show_original = reinterpret_cast<ShowFn>(o);
        g_active = g_gate_report;
    }
    o = nullptr;
    if (HookOne(g_base + kAttemptBattleRetreat, reinterpret_cast<void*>(&AttemptDetour), &o,
                "RaidUI::Panel::QuestInfo::AttemptBattleRetreat")) {
        g_attempt_original = reinterpret_cast<AttemptFn>(o);
    }
    o = nullptr;
    if (HookOne(g_base + kCampaignPartyRetreat, reinterpret_cast<void*>(&CampaignRetreatDetour),
                &o, "Battle::CampaignPartyRetreat")) {
        g_campaign_original = reinterpret_cast<RetreatFn>(o);
    }

    if (g_active) {
        Logf("retreat probe ON  ShowRetreatButton rva=0x%llX -- reports which of the "
             "five gates keeps the retreat button off the screen, and changes nothing",
             static_cast<unsigned long long>(kShowRetreatButton));
    }
    return g_active;
}

} // namespace ddc
