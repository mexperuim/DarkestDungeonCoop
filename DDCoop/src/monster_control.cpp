// monster_control.cpp -- player 2 chooses what the monsters do.

#include "monster_control.h"
#include "monster_view.h"
#include "skill_info.h"
#include "ini_gate.h"
#include "seats.h"

#include <windows.h>
#include <cstdio>

#include "hover_probe.h"
#include "log.h"
#include "net.h"
#include "monster_prompt.h"
#include "window_label.h"

namespace ddc {
bool AutoOn();      // auto-battle, see AutoAnswer
extern int g_auto;
namespace {

bool g_enabled = false;

// The horizontal slice of the window the hero party occupies, as fractions of
// client width. Defaults eyeballed for the battle layout; adjustable without a
// rebuild because the correct values are a fact about the renderer, not the mod.
double g_party_left  = 0.06;
double g_party_right = 0.46;

// Skills and target ranks are both picked with 1..9: a monster never has more
// skills than that and a party never has more than four ranks.
//
// Both the number ROW and the NUMPAD count. They are different virtual keys
// ('1' is 0x31, numpad 1 is 0x61), and a player reaching for "1" has no reason
// to care which one the code happened to check.
// Keep the window alive while this thread is blocked.
//
// A long wait on the game's main thread stops the Windows message queue being
// drained, so the window stops repainting and Windows marks it "Not responding".
// That is not cosmetic here: an unresponsive window cannot reliably take focus,
// and monster control needs focus to read the player's keys -- so the wait
// actively prevented the thing it was waiting for.
//
// Pumping messages does NOT advance game logic. It repaints, handles focus, and
// lets SDL queue input the game will consume later through its own PollEvent.
void PumpMessages() {
    MSG msg;
    int guard = 0;
    while (guard++ < 64 && PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
}

bool NumberKeyDown(int index) {
    return (GetAsyncKeyState('1' + index) & 0x8000) ||
           (GetAsyncKeyState(VK_NUMPAD1 + index) & 0x8000);
}

bool OurWindowIsForeground() {
    const HWND fg = GetForegroundWindow();
    if (!fg) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

// --- pre-selection --------------------------------------------------------

// Answers waiting for the turns they belong to.
//
// SEVERAL, not one. Queuing a single decision meant answering for one monster
// and then watching a different one act first with nothing queued for it -- so
// its turn blocked anyway, and the answer already given sat unused. A live run
// queued five decisions and consumed none for exactly this reason.
//
// The player answers whichever monster is asked about; the queue holds them all
// until their turns arrive, in whatever order that happens.
constexpr int kMaxQueued = 8;

struct Queued {
    bool     have;
    unsigned guid;
    int      skill;
    int      rank;
    bool     ally;   // rank is on the creature's own side (a guard, a heal)
};
Queued g_queued[kMaxQueued] = {};

// THE ALLY RANKS THE CHOSEN SKILL MAY AIM AT, as the panel worked them out this
// frame (0: the skill aims at the heroes, or none is chosen). 2026-11-13 hand test:
// with a guard chosen the player clicked the Guardian's allies in the battle itself,
// and the click road only knew the heroes' half of the screen.
unsigned g_ally_targets = 0;

bool HasQueuedFor(unsigned guid) {
    for (int i = 0; i < kMaxQueued; ++i) {
        if (g_queued[i].have && g_queued[i].guid == guid) return true;
    }
    return false;
}

void StoreQueued(unsigned guid, int skill, int rank, bool ally = false) {
    for (int i = 0; i < kMaxQueued; ++i) {
        if (g_queued[i].have && g_queued[i].guid != guid) continue;
        g_queued[i] = Queued{true, guid, skill, rank, ally};
        return;
    }
}

// What is being asked right now, across frames rather than inside a wait loop.
unsigned g_asking_guid = 0;
int      g_asking_skill = -1;      // -1 while still choosing a skill
unsigned g_asking_legal = 0;
int      g_asking_count = 0;
char     g_asking_name[48] = {};

// Edge detection has to persist BETWEEN frames now. Inside the old wait loop a
// key could be watched from up to down in one place; spread across frames the
// previous state has to be carried explicitly, or one press would register on
// every frame it stays down.
bool g_prev_num[9] = {};
bool g_prev_mouse = false;

void ResetAsking() {
    g_asking_guid = 0;
    g_ally_targets = 0;
    g_asking_skill = -1;
    g_asking_count = 0;
    g_asking_legal = 0;
    g_asking_name[0] = 0;
    ClearMonsterPrompt();
    SetWindowPrompt(nullptr);
}

void PublishAsking() {
    char opts[96] = {};
    int ow = 0;
    for (int i = 0; i < g_asking_count; ++i) {
        const bool legal = (g_asking_legal == 0) || (g_asking_legal & (1u << i));
        ow += snprintf(opts + ow, sizeof(opts) - static_cast<size_t>(ow), "%s%d%s",
                       i ? " " : "", i + 1, legal ? "" : "(x)");
    }
    char prompt[192];
    if (g_asking_skill < 0) {
        snprintf(prompt, sizeof(prompt), ">>> %s (next): press %s for skill <<<",
                 g_asking_name, opts);
    } else {
        snprintf(prompt, sizeof(prompt),
                 ">>> %s: skill %d -- now click a hero, or press 1-4 <<<",
                 g_asking_name, g_asking_skill + 1);
    }
    SetWindowPrompt(prompt);
}

} // namespace

void SetPartyBand(double left_pct, double right_pct) {
    if (left_pct >= 0.0 && right_pct > left_pct && right_pct <= 1.0) {
        g_party_left = left_pct;
        g_party_right = right_pct;
    }
}

void InstallMonsterControl(int enabled) {
    // Only the side that owns the monsters. On the host they are Remote and
    // arrive over the wire; prompting there would be asking the wrong player.
    g_enabled = (enabled != 0) && (CurrentRole() == Role::Guest);
    if (g_enabled) {
        Logf("monster control ON  -- this player commands its monsters (the panel, "
             "or 1-9 skill then 1-4 / click a hero; ESC lets the game choose)");
    }
}

bool MonsterControlEnabled() { return g_enabled; }

// Which hero rank the cursor is over, or -1 if it is outside the party.
//
// Heroes occupy the LEFT of the battle screen, ranks running 4,3,2,1 left to
// right -- rank 1 is the front, nearest the monsters. So the leftmost band is
// rank 4 and the rightmost is rank 1.
//
// This is geometry, not game state: the mod has no screen-position-to-actor
// mapping, and finding one would mean reversing the renderer. Bands are a
// fraction of the client width so the arithmetic survives a resolution change,
// and the raw cursor x is logged on every pick so the split can be corrected
// against what the player actually clicked.
int RankUnderCursor() {
    // Ask the engine first.
    //
    // The band arithmetic below was calibrated by eye and is wrong -- a click
    // meant for rank 4 arrived as rank 3 every time -- and re-calibrating it
    // would only be a better guess, still tied to one resolution and one party
    // layout. The engine already knows exactly what the cursor is on; that is
    // how the status bar can say "Bone Soldier  HP: 10/10" the moment you cross
    // one. See kRaidDisplay_HoveredActor.
    //
    // The band survives as a fallback for the moments the engine's field is not
    // available -- before the RaidDisplay has been seen, or with the cursor over
    // a corpse the controller table does not hold.
    const int hovered = HoveredRank();
    if (hovered >= 0 && HoveredIsHero()) return hovered;

    int w = 0, h = 0, x = 0, y = 0;
    if (!GetWindowMetrics(&w, &h) || !GetCursorInWindow(&x, &y)) return -1;
    if (w <= 0) return -1;
    if (x < 0 || x >= w || y < 0 || y >= h) return -1;

    const double left = w * g_party_left;
    const double right = w * g_party_right;
    if (x < left || x >= right) return -1;              // not over the party

    const double band = (right - left) / 4.0;
    int slot = static_cast<int>((x - left) / band);     // 0 = leftmost
    if (slot < 0) slot = 0;
    if (slot > 3) slot = 3;
    return 3 - slot;                                     // leftmost is rank 4
}

// Which MONSTER rank the cursor is over, or -1. The engine's hovered unit first
// (when it is a monster); otherwise the mirror of the heroes' band: monsters stand
// on the RIGHT, rank 1 nearest the heroes, so the leftmost monster band is rank 1.
//
// The fallback is what an ally skill needs: with the engine not choosing this
// skill itself, its "unit under the cursor" did not follow the cursor onto the
// monsters -- 12-07 hand test, the Pelagic Guardian's guard refused click after
// click ("not an ally this skill can reach") until one landed on rank 1.
int AllyRankUnderCursor() {
    const int hovered = HoveredRank();
    if (hovered >= 0 && !HoveredIsHero()) return hovered;

    int w = 0, h = 0, x = 0, y = 0;
    if (!GetWindowMetrics(&w, &h) || !GetCursorInWindow(&x, &y)) return -1;
    if (w <= 0 || x < 0 || x >= w || y < 0 || y >= h) return -1;
    const double left = w * (1.0 - g_party_right);
    const double right = w * (1.0 - g_party_left);
    if (x < left || x >= right) return -1;              // not over the monsters
    const double band = (right - left) / 4.0;
    int slot = static_cast<int>((x - left) / band);     // 0 = leftmost = rank 1
    if (slot < 0) slot = 0;
    if (slot > 3) slot = 3;
    return slot;
}

// DEVELOPER TEST ONLY ([diag] auto_monsters=1): answer this side's monster turns
// without a player, so a whole fight can be played unattended by the harness.
// Picks the lowest legal skill and the front rank -- what it chooses does not
// matter, that both games agree on it does.
// AUTO-BATTLE on the guest: every monster turn is played by the game's own
// monster brain, through the same "let the game choose" answer the panel offers
// (verified identical on both machines). Switched with F8 or the co-op panel;
// [diag] auto_monsters=1 starts with it on.
int g_auto = -1;   // -1: not read from the ini yet

bool AutoOn() {
    if (g_auto < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        g_auto = DdcIniInt("diag", "auto_monsters", 0, ini) > 0 ? 1 : 0;
    }
    return g_auto > 0;
}

// DEVELOPER TEST ONLY ([diag] test_monster_pick=1): answer this side's monster
// turns AS A PLAYER WOULD, through the same queued answer a panel click makes:
// usable skills in turn, aimed at the LAST thing it can reach (the back hero, or
// for a guard/heal the farthest ally that is not itself) -- rarely the game's own
// pick, which is what the player-pick path has to override on every game. Logs the
// intended unit so the DECISION lines can be checked against it.
int g_test_pick = -1;
unsigned g_test_turns = 0;
bool TestPickAnswer(unsigned guid, int skill_count, unsigned legal_mask) {
    if (g_test_pick < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        g_test_pick = DdcIniInt("diag", "test_monster_pick", 0, ini) > 0 ? 1 : 0;
    }
    if (g_test_pick <= 0) return false;
    if (!guid || skill_count <= 0 || HasQueuedFor(guid)) return true;
    const MonsterViewData& v = CurrentMonsterViewData();
    const ViewMonster* me = nullptr;
    for (int i = 0; i < v.monster_count; ++i) if (v.monsters[i].guid == guid) me = &v.monsters[i];
    int legal[32] = {}, nl = 0;
    for (int i = 0; me && i < me->skill_count && i < 32; ++i) {
        if (me->skills[i].legal && (!legal_mask || (legal_mask & (1u << i)))) legal[nl++] = i;
    }
    if (!me || !nl) {
        // Never leave the turn unanswered (2026-12-08: the first turn of a fight found
        // no view of this monster yet, returned here, and the fight waited forever).
        // Say why once, then answer with the first legal skill and let the game aim.
        static unsigned said = 0;
        if (said != guid) {
            said = guid;
            char seen[160] = {};
            for (int i = 0; i < v.monster_count && strlen(seen) < 140; ++i)
                snprintf(seen + strlen(seen), sizeof(seen) - strlen(seen), " %u", v.monsters[i].guid);
            Logf("MONSTER CONTROL: DEVELOPER TEST -- no pick from the view for guid=%u (%s; view has %d "
                 "monster(s):%s; legal mask 0x%X) -- the first legal skill, the game aims",
                 guid, !me ? "not in the view" : "no legal skill in the view", v.monster_count, seen,
                 legal_mask);
        }
        int first = -1;
        for (int i = 0; i < skill_count && i < 32 && first < 0; ++i)
            if (!legal_mask || (legal_mask & (1u << i))) first = i;
        if (first < 0) return false;
        StoreQueued(guid, first, -1, false);
        return true;
    }
    const int skill = legal[g_test_turns++ % nl];
    const ViewSkill& sk = me->skills[skill];
    SkillInfo info;
    const bool ally = LookupMonsterSkill(me->id_name, sk.name, &info) && info.found && info.targets_allies;
    int rank = -1;
    const char* who = "?";
    unsigned tg = 0;
    for (int r = 3; r >= 0 && rank < 0; --r) {
        if (ally) {
            if (info.target_ranks && !(info.target_ranks & (1u << r))) continue;
            for (int i = 0; i < v.monster_count; ++i) {
                const ViewMonster& m = v.monsters[i];
                if (m.hp <= 0.0f || !(m.rank_mask & (1u << r)) || strstr(m.id_name, "corpse")) continue;
                if (m.guid == guid && !info.self_target_ok) continue;
                rank = r; who = m.name; tg = m.guid; break;
            }
        } else {
            if (sk.needs_targets && !(sk.target_mask & (1u << r))) continue;
            for (int h = 0; h < v.hero_count; ++h) {
                if (!v.heroes[h].alive || !(v.heroes[h].rank_mask & (1u << r))) continue;
                rank = r; who = v.heroes[h].name; tg = v.heroes[h].guid; break;
            }
        }
    }
    StoreQueued(guid, skill, rank, ally && rank >= 0);
    Logf("MONSTER CONTROL: DEVELOPER TEST -- %s plays skill %d (%s) on %s %s at rank %d (guid=%u)",
         me->name, skill + 1, sk.name, ally ? "its ally" : "the hero", who, rank + 1, tg);
    return true;
}

bool AutoAnswer(unsigned guid, int skill_count, unsigned /*legal_mask*/) {
    if (!AutoOn() || !guid || skill_count <= 0) return false;
    // Nothing is queued: with auto-battle on the turn is never claimed, so the
    // engine's own monster AI plays it (player_monster.cpp). Only the question
    // is suppressed, and a half-made choice abandoned.
    if (g_asking_guid) ResetAsking();
    MonsterControlForgetQueued(guid);
    return true;
}

void MonsterControlTick(unsigned next_guid, const char* name, unsigned rank_mask,
                        int skill_count, unsigned legal_mask) {
    if (!g_enabled) return;
    if (AutoAnswer(next_guid, skill_count, legal_mask)) return;
    if (TestPickAnswer(next_guid, skill_count, legal_mask)) return;

    // A half-made choice is NOT abandoned because the prediction moved on.
    //
    // The predicted next actor changes as the battle advances, and the first
    // version reset on every change -- so picking a skill and then reaching for
    // a target lost the skill the moment the prediction shifted to another
    // monster. Two skills were chosen ahead in a live run and neither ever
    // became a queued decision.
    //
    // Once a skill is picked, the question stays on that monster until the
    // target completes it. Whether it was the right monster is settled at
    // consumption time, by guid.
    const bool mid_choice = (g_asking_guid != 0 && g_asking_skill >= 0);
    if (mid_choice) {
        next_guid = g_asking_guid;
    }

    // Nothing of ours coming up, or the answer for it is already queued.
    if (next_guid == 0 || HasQueuedFor(next_guid)) {
        if (!mid_choice && g_asking_guid != 0 && g_asking_guid != next_guid) ResetAsking();
        return;
    }

    if (g_asking_guid != next_guid) {          // a new monster to ask about
        ResetAsking();
        g_asking_guid = next_guid;
        g_asking_count = (skill_count < 9) ? skill_count : 9;
        g_asking_legal = legal_mask;
        strncpy_s(g_asking_name, name && name[0] ? name : "monster", _TRUNCATE);
        PublishAsking();
        Logf("MONSTER CONTROL: choose ahead for %s (guid=%u) -- the game keeps running",
             g_asking_name, next_guid);
    }

    MonsterControlPollInput();
}

void MonsterControlPollInput() {
    if (!g_enabled || g_asking_guid == 0) return;
    if (!OurWindowIsForeground()) return;

    if (g_asking_skill < 0) {
        for (int i = 0; i < g_asking_count; ++i) {
            const bool down = NumberKeyDown(i);
            const bool edge = down && !g_prev_num[i];
            g_prev_num[i] = down;
            if (!edge) continue;

            const bool legal = (g_asking_legal == 0) || (g_asking_legal & (1u << i));
            if (!legal) {
                // Refused, as in the blocking path: an unusable skill never
                // reaches the execution seam, so nothing would be sent and the
                // other player would wait for a decision that never comes.
                Logf("MONSTER CONTROL: %s -- skill %d is unusable from this rank; refused",
                     g_asking_name, i + 1);
                continue;
            }
            g_asking_skill = i;
            SetPromptAwaitingTarget(i);
            PublishAsking();
            Logf("MONSTER CONTROL: %s -> skill %d (queued ahead)", g_asking_name, i + 1);
            break;
        }
        return;
    }

    // AN ALLY SKILL: click the ally in the battle (the engine says which creature is
    // under the cursor), or press its rank. Only ranks the panel found in reach.
    if (g_ally_targets) {
        int ally = -1;
        const bool down = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        if (down && !g_prev_mouse) {
            const int r = AllyRankUnderCursor();
            int cx = 0, cy = 0, cw = 0;
            GetCursorInWindow(&cx, &cy);
            GetWindowMetrics(&cw, nullptr);
            Logf("MONSTER CONTROL: ally click x=%d y=%d of %d  band %.0f..%.0f  hovered %d -> rank %d",
                 cx, cy, cw, cw * (1.0 - g_party_right), cw * (1.0 - g_party_left),
                 HoveredRank() + 1, r + 1);
            if (r >= 0 && (g_ally_targets & (1u << r))) {
                ally = r;
            } else if (r >= 0) {
                Logf("MONSTER CONTROL: %s -- the ally at rank %d is not one this skill can reach",
                     g_asking_name, r + 1);
            }
        }
        g_prev_mouse = down;
        if (ally < 0) {
            for (int i = 0; i < 4; ++i) {
                const bool k = NumberKeyDown(i);
                const bool edge = k && !g_prev_num[i];
                g_prev_num[i] = k;
                if (edge && (g_ally_targets & (1u << i))) { ally = i; break; }
            }
        }
        if (ally < 0) return;
        StoreQueued(g_asking_guid, g_asking_skill, ally, true);
        Logf("MONSTER CONTROL: %s -> target its ally at rank %d (in the battle)",
             g_asking_name, ally + 1);
        ResetAsking();
        return;
    }

    // Choosing a target: click a hero, or press a rank.
    int rank = -1;
    const bool mouse = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    bool by_click = false;
    if (mouse && !g_prev_mouse) {
        rank = RankUnderCursor();
        by_click = true;
        // Record the raw click, not just the rank it was turned into.
        //
        // A click meant for rank 4 kept arriving as rank 3, and there was no way
        // to tell whether the band is too wide, too far left, or the party is
        // simply not where it is assumed to be -- the log only ever showed the
        // answer, never the question. With the cursor position and the band
        // edges here, calibration is arithmetic instead of another guess.
        int cx = 0, cy = 0, cw = 0;
        GetCursorInWindow(&cx, &cy);
        GetWindowMetrics(&cw, nullptr);
        Logf("MONSTER CONTROL: click x=%d y=%d of %d  band %.0f..%.0f  -> rank %d",
             cx, cy, cw, cw * g_party_left, cw * g_party_right, rank + 1);
    }
    g_prev_mouse = mouse;

    if (rank < 0) {
        for (int i = 0; i < 4; ++i) {
            const bool down = NumberKeyDown(i);
            const bool edge = down && !g_prev_num[i];
            g_prev_num[i] = down;
            if (edge) { rank = i; break; }
        }
    }
    if (rank < 0) return;

    StoreQueued(g_asking_guid, g_asking_skill, rank);
    Logf("MONSTER CONTROL: %s -> target rank %d (%s)",
         g_asking_name, rank + 1, by_click ? "clicked" : "keyboard");
    ResetAsking();
}

// Log every left-click during a battle, whatever the mod is doing.
//
// Calibrating the party band needs the screen position of all four heroes, and
// the click handler cannot supply it: the first click ANSWERS the prompt, so a
// turn only ever yields one point. Two sessions of "click each hero left to
// right" produced x=236 and x=233 -- the same hero twice, once per turn.
//
// This is pure diagnostics, edge-detected on its own state so it cannot disturb
// the prompt's own click handling, and it decides nothing.
bool HasQueuedDecision(unsigned guid) { return HasQueuedFor(guid); }

// --- the same two choices, made by clicking a panel instead of typing --------
//
// The keyboard path above is the only way to command a monster today: press a
// number for the skill, then a number or a click in a band of screen calibrated
// by eye. That is a keypad, not an interface, and the band has mis-delivered
// clicks (rank 4 arriving as rank 3) since it was written.
//
// These are the same two steps, addressable by a UI: pick skill N, then pick
// rank R. Identical rules to the keyboard -- an illegal skill is refused here
// too, because an unusable skill never reaches the execution seam and the other
// player would wait forever for a decision that cannot come.
bool MonsterControlUiPickSkill(int index) {
    if (!g_enabled || g_asking_guid == 0) return false;
    if (index < 0 || index >= g_asking_count) return false;
    if (g_asking_skill >= 0) return false;              // already chosen
    const bool legal = (g_asking_legal == 0) || (g_asking_legal & (1u << index));
    if (!legal) {
        Logf("MONSTER CONTROL: %s -- skill %d is unusable from this rank; refused",
             g_asking_name, index + 1);
        return false;
    }
    g_asking_skill = index;
    SetPromptAwaitingTarget(index);
    PublishAsking();
    Logf("MONSTER CONTROL: %s -> skill %d (panel)", g_asking_name, index + 1);
    return true;
}

void MonsterControlSetAllyTargets(unsigned mask) { g_ally_targets = mask; }

bool MonsterControlUiPickTarget(int rank, bool ally) {
    if (!g_enabled || g_asking_guid == 0) return false;
    if (g_asking_skill < 0) return false;               // no skill chosen yet
    if (rank < 0 || rank > 3) return false;
    StoreQueued(g_asking_guid, g_asking_skill, rank, ally);
    Logf("MONSTER CONTROL: %s -> target %s rank %d (panel)", g_asking_name,
         ally ? "its ally at" : "the hero at", rank + 1);
    ResetAsking();
    return true;
}

// Nothing this monster can do is usable -- every skill is out of rank or out of
// reach. The player cannot make a choice that executes, so hand this one turn to
// the game: kLetGameChoose is picked up where the queued answer is consumed.
bool MonsterControlUiPass() {
    if (!g_enabled || g_asking_guid == 0) return false;
    StoreQueued(g_asking_guid, kPassTurn, -1);
    Logf("MONSTER CONTROL: %s -> pass (panel)", g_asking_name);
    ResetAsking();
    return true;
}

bool MonsterControlUiLetGameChoose() {
    if (!g_enabled || g_asking_guid == 0) return false;
    StoreQueued(g_asking_guid, kLetGameChoose, -1);
    Logf("MONSTER CONTROL: %s -> let the game choose (panel)", g_asking_name);
    ResetAsking();
    return true;
}

int MonsterControlChosenSkill() { return g_asking_skill; }

// With nobody on the Monsters team the game plays them (on the host; every
// guest's are Remote and never ask).
bool MonsterAutoBattle() { return MonstersPlayedByGame() || (g_enabled && AutoOn()); }

void SetMonsterAutoBattle(bool on) {
    AutoOn();                                   // read the ini once first
    if ((g_auto > 0) == on) return;
    g_auto = on ? 1 : 0;
    // Switching on abandons a half-made choice; the next tick answers the turn.
    if (on && g_asking_guid) ResetAsking();
    Logf("monster control: auto-battle %s", on ? "ON -- the game plays your monsters (F8 to take over)"
                                              : "OFF -- your monsters are yours again");
}

unsigned MonsterControlAskingGuid() { return g_asking_guid; }

void MonsterControlCancelAsking() {
    if (g_asking_guid == 0) return;
    Logf("MONSTER CONTROL: %s is gone -- dropping the question", g_asking_name);
    ResetAsking();
}

// Forget an answer whose monster never got to use it.
void MonsterControlForgetQueued(unsigned guid) {
    for (int i = 0; i < kMaxQueued; ++i) {
        if (g_queued[i].have && g_queued[i].guid == guid) g_queued[i].have = false;
    }
}

void MonsterControlPruneQueued(const unsigned* live_guids, int count) {
    for (int i = 0; i < kMaxQueued; ++i) {
        if (!g_queued[i].have) continue;
        bool alive = false;
        for (int k = 0; k < count; ++k) {
            if (live_guids[k] == g_queued[i].guid) { alive = true; break; }
        }
        if (!alive) {
            Logf("MONSTER CONTROL: dropping a queued answer for guid=%u -- it is gone",
                 g_queued[i].guid);
            g_queued[i].have = false;
        }
    }
}

// THE TURN COULD NOT BE HANDED TO THE PLAYER WHILE THE GAME RUNS -- ask through
// the panel anyway (player report 2026-10-21: "the game freezes for a full 2
// minutes every time an enemy goes to take an action").
//
// A monster this game commands normally waits for its answer in the engine's own
// skill selection (player_monster.cpp claims the turn), with the game running.
// When that claim is not made -- the engine would not take it for this unit, or
// it was never installed -- the turn reaches the AI selector, and the answer has
// to be collected here, inside it. That used to be the old keyboard prompt: it
// asked in the window title only, ignored the co-op panel the player actually
// uses, and gave up after 60 s for the skill and 60 s more for the target -- two
// minutes of frozen game per monster turn, after which the AI played it anyway.
//
// Now the question is the panel's ordinary one, answered by the panel or by the
// number keys exactly as in the running game. No clock: it ends when the player
// answers, presses ESC (the game chooses), or turns auto-battle on.
bool WaitForPanelAnswer(unsigned guid, const char* name, int skill_count, unsigned legal_mask) {
    if (!g_enabled || AutoOn() || !guid) return false;
    if (HasQueuedFor(guid)) return true;

    // A half-made choice for a monster whose turn this is not would keep the
    // question on that one for good (MonsterControlTick's mid-choice rule); the
    // turn standing here is the real one.
    if (g_asking_guid && g_asking_guid != guid) ResetAsking();

    Logf("MONSTER CONTROL: %s's turn is waiting for your choice in the co-op panel -- "
         "the game stands still until you choose (ESC lets the game choose)",
         name && name[0] ? name : "monster");
    for (;;) {
        if (HasQueuedFor(guid)) return true;
        if (AutoOn()) {
            Logf("MONSTER CONTROL: auto-battle is on -- the game plays this turn");
            ResetAsking();
            return false;
        }
        if (OurWindowIsForeground() && (GetAsyncKeyState(VK_ESCAPE) & 0x8000)) {
            Logf("MONSTER CONTROL: ESC -- the game chooses for %s", g_asking_name);
            StoreQueued(guid, kLetGameChoose, -1);
            ResetAsking();
            return true;
        }
        MonsterControlTick(guid, name, 0, skill_count, legal_mask);
        NetPoll();
        PumpMessages();
        PumpOverlayFrame();
        Sleep(1);
    }
}

bool TakeQueuedDecision(unsigned guid, int* skill_index, int* target_rank, bool* ally) {
    for (int i = 0; i < kMaxQueued; ++i) {
        if (!g_queued[i].have || g_queued[i].guid != guid) continue;
        // Matched by guid: initiative can change between the question and the
        // turn, and applying an answer meant for a different monster would be
        // worse than simply asking again.
        if (skill_index) *skill_index = g_queued[i].skill;
        if (target_rank) *target_rank = g_queued[i].rank;
        if (ally) *ally = g_queued[i].ally;
        g_queued[i].have = false;
        return true;
    }
    return false;
}

} // namespace ddc
