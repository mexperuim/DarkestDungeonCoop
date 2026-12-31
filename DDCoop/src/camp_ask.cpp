// camp_ask.cpp -- a guest's camping skills, done by the host. See camp_ask.h.
//
// Engine facts (build 6AE4C882, Overlay_Camp::Skills 0x70A1E0, its skill button 0x71F000 and
// PerformCampingSkill 0x5C7420, read 2026-12-29):
//  - A skill is named by its place among the hero's equipped camping skills (vector<uint32>
//    Hero+0x1398); 0x5D3B80(hero, place) gives the skill, or null.
//  - CampingSkill: +0x48 id hash, +0x50 respite cost, +0x54 uses per camp, +0x58/+0x60 its
//    effects (0xF8 each, +0x40 = who it is for). An effect for an "individual" needs a target
//    other than the hero; without one the skill acts at once and the target is 0.
//  - Respite left: Raid+0x511C. Uses so far: std::map at Raid+0x5120, key {hero id, skill id}.
//  - PerformCampingSkill CHECKS NOTHING: it subtracts the cost from an unsigned respite. The
//    game's buttons do the checking, so here the host does it, for guests and for its own
//    second click.
#include "camp_ask.h"

#include <windows.h>
#include <cstdio>
#include <cstring>

#include "controller.h"
#include "dd_offsets.h"
#include "game_state.h"
#include "hero_say.h"
#include "ini_gate.h"
#include "log.h"
#include "net.h"
#include "seats.h"
#include "window_label.h"

namespace ddc {
namespace {

constexpr int kPhaseSkills = 6;
constexpr ptrdiff_t kRaid_PartyBegin = 0x08, kRaid_PartyEnd = 0x10;
constexpr ptrdiff_t kRaid_CampPhase = 0x5118, kRaid_Respite = 0x511C, kRaid_CampUses = 0x5120;
constexpr ptrdiff_t kHero_Id = 0x137C;                  // the key the camp counts uses by
constexpr ptrdiff_t kFindCampingSkill = 0x5D3B80;
constexpr ptrdiff_t kSkill_Id = 0x48, kSkill_Cost = 0x50, kSkill_Uses = 0x54;
constexpr ptrdiff_t kSkill_Effects = 0x58, kSkill_EffectsEnd = 0x60, kEffect_For = 0x40;
constexpr size_t kEffectStride = 0xF8;
constexpr ptrdiff_t kForIndividual = 0x2A6CC24;         // the hash of "individual"
constexpr ptrdiff_t kDisplay_Popup = 0x2F10;            // the camp screen takes no click while set

enum Why : uint8_t { kDone = 0, kNotYours, kNoSkill, kNoRespite, kUsedUp, kBadTarget, kTooLate, kHostOnly };

const char* WhyText(uint8_t w) {
    switch (w) {
    case kNotYours:  return "I'm not your hero.";
    case kNoSkill:   return "The host's game doesn't know this skill of mine.";
    case kNoRespite: return "There isn't enough respite left for that.";
    case kUsedUp:    return "I've already done that tonight.";
    case kBadTarget: return "That one has to be for somebody else.";
    case kTooLate:   return "Too late, we're breaking camp.";
    case kHostOnly:  return "The host uses the camping skills in this game.";
    default:         return "That didn't work.";
    }
}

uintptr_t Base() { return reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr)); }
template <typename T> T At(uintptr_t p, ptrdiff_t off) { return *reinterpret_cast<const T*>(p + off); }

int PartySize(uintptr_t raid) {
    return static_cast<int>((At<uintptr_t>(raid, kRaid_PartyEnd) - At<uintptr_t>(raid, kRaid_PartyBegin)) / 8);
}
uintptr_t PartyHero(uintptr_t raid, uint32_t i) {
    return static_cast<int>(i) < PartySize(raid) ? At<uintptr_t>(At<uintptr_t>(raid, kRaid_PartyBegin), i * 8) : 0;
}
int PartyPlace(uintptr_t raid, unsigned guid) {
    for (int i = 0; i < PartySize(raid); ++i) {
        const uintptr_t h = PartyHero(raid, i);
        if (h && ActorGuid(h) == guid) return i;
    }
    return -1;
}

int SeatOf(unsigned guid) {
    UnitRow rows[12] = {};
    const int n = SeatUnitRows(rows, 12);
    for (int i = 0; i < n; ++i) if (rows[i].is_hero && rows[i].wire_guid == guid) return rows[i].seat;
    return -1;
}

uintptr_t FindSkill(uintptr_t hero, int32_t place) {
    if (place < 0) return 0;
    return reinterpret_cast<uintptr_t (*)(uintptr_t, uint32_t)>(Base() + kFindCampingSkill)(hero, place);
}

unsigned UsesSoFar(uintptr_t raid, unsigned hero_id, unsigned skill_id) {
    const uintptr_t head = At<uintptr_t>(raid, kRaid_CampUses);
    uintptr_t n = head ? At<uintptr_t>(head, 8) : 0;    // MSVC std::map: the root is the head's parent
    for (int guard = 0; n && !At<char>(n, 0x19) && guard < 64; ++guard) {
        const unsigned a = At<unsigned>(n, 0x1C), b = At<unsigned>(n, 0x20);
        if (a == hero_id && b == skill_id) return At<unsigned>(n, 0x28);
        const bool less = a < hero_id || (a == hero_id && b < skill_id);
        n = At<uintptr_t>(n, less ? 0x10 : 0x00);
    }
    return 0;
}

bool NeedsTarget(uintptr_t skill) {
    const unsigned individual = At<unsigned>(Base(), kForIndividual);
    for (uintptr_t e = At<uintptr_t>(skill, kSkill_Effects), end = At<uintptr_t>(skill, kSkill_EffectsEnd);
         e && e < end; e += kEffectStride) {
        if (At<unsigned>(e, kEffect_For) == individual) return true;
    }
    return false;
}

// The game's own button rules, in one place.
Why Check(uintptr_t raid, uint32_t performer, int32_t place, uint32_t target) {
    const uintptr_t hero = PartyHero(raid, performer);
    const uintptr_t skill = hero ? FindSkill(hero, place) : 0;
    if (!skill) return kNoSkill;
    if (UsesSoFar(raid, At<unsigned>(hero, kHero_Id), At<unsigned>(skill, kSkill_Id)) >= At<unsigned>(skill, kSkill_Uses))
        return kUsedUp;
    if (At<unsigned>(skill, kSkill_Cost) > At<unsigned>(raid, kRaid_Respite)) return kNoRespite;
    if (NeedsTarget(skill) && (target == performer || !PartyHero(raid, target))) return kBadTarget;
    return kDone;
}

struct Ask { CampAskMsg m; uint8_t from; };
Ask g_asks[16] = {};
int g_ask_count = 0;
uint32_t g_my_ask = 0;          // guest: the request waiting for an answer (0: none)
uint32_t g_ask_id = 0;
int g_may = -1;

const char* IniPath() {
    static char ini[MAX_PATH] = {};
    if (!ini[0]) {
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
    }
    return ini;
}

uintptr_t Raid() { return At<uintptr_t>(Base(), off::kGlobal_Raid); }

void Say(uintptr_t raid, unsigned guid, const char* text) {
    const int i = PartyPlace(raid, guid);
    if (i >= 0) ActorSay(PartyHero(raid, i), "ddcoop_camp", text);
}

void Answer(const Ask& a, uint8_t why) {
    CampAnswerMsg r{};
    r.id = a.m.id;
    r.performer = a.m.performer;
    r.why = why;
    SendCampAnswer(a.from, r);
    if (why) Logf("camp: %s's camping skill was not used -- %s", PlayerName(a.from), WhyText(why));
}

void ServeOne(uintptr_t raid, CampPerformFn perform) {
    const Ask a = g_asks[0];
    memmove(g_asks, g_asks + 1, sizeof(Ask) * --g_ask_count);
    const int who = PartyPlace(raid, a.m.performer);
    if (!GuestsMayCamp()) return Answer(a, kHostOnly);
    if (who < 0 || SeatOf(a.m.performer) != a.from) return Answer(a, kNotYours);
    // The place in the list is this game's; the skill itself is named by its id.
    int32_t place = -1;
    for (int32_t p = 0; p < 16; ++p) {
        const uintptr_t s = FindSkill(PartyHero(raid, who), p);
        if (!s) break;
        if (At<unsigned>(s, kSkill_Id) == a.m.skill_id) { place = p; break; }
    }
    int target = a.m.target ? PartyPlace(raid, a.m.target) : 0;
    if (target < 0) return Answer(a, kBadTarget);
    const Why why = Check(raid, who, place, target);
    if (why) return Answer(a, why);
    Logf("camp: %s uses a camping skill (hero %d on hero %d)", PlayerName(a.from), who, target);
    perform(raid, who, place, target);
    Answer(a, kDone);
}

} // namespace

bool GuestsMayCamp() {
    if (g_may < 0) g_may = DdcIniInt("coop", "guest_camp", 1, IniPath()) != 0;
    return g_may == 1;
}

void SetGuestsMayCamp(bool on) {
    g_may = on;
    WritePrivateProfileStringA("coop", "guest_camp", on ? "1" : "0", IniPath());
    Logf("camp: guests %s use their own heroes' camping skills", on ? "may" : "may not");
}

bool CampClickAllowed(int x, int y) {
    if (CurrentRole() != Role::Guest || !NetPeerConnected() || CurrentGameState() != 8) return false;
    int w = 0, h = 0;
    if (!GetWindowMetrics(&w, &h) || w <= 0 || h <= 0) return false;
    __try {
        const uintptr_t raid = Raid();
        if (!raid || At<int>(raid, kRaid_CampPhase) != kPhaseSkills) return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
    // The game's 1920x1080 layout: the skill icons, and the heroes round the fire. Rest,
    // the items and the quest menu stay the host's.
    float lx = 0, ly = 0;
    WindowToLayout(static_cast<float>(x), static_cast<float>(y), w, h, &lx, &ly);
    return (lx >= 515 && lx <= 940 && ly >= 745 && ly <= 840) ||
           (lx >= 345 && lx <= 1440 && ly >= 340 && ly <= 730);
}

bool CampSkillIntercept(uintptr_t raid, uint32_t performer, int32_t slot, uint32_t target) {
    if (!NetPeerConnected()) return false;
    __try {
        const uintptr_t hero = PartyHero(raid, performer);
        if (!hero) return false;
        if (CurrentRole() == Role::Host) {
            const Why why = Check(raid, performer, slot, target);
            if (!why) return false;
            Logf("camp: the host's own click came too late -- %s", WhyText(why));
            ActorSay(hero, "ddcoop_camp", WhyText(why));
            return true;
        }
        if (CurrentRole() != Role::Guest) return false;
        const uintptr_t skill = FindSkill(hero, slot), to = PartyHero(raid, target);
        const unsigned guid = ActorGuid(hero);
        if (SeatOf(guid) != static_cast<int>(NetMyPlayer())) {
            ActorSay(hero, "ddcoop_camp", WhyText(kNotYours));
            return true;
        }
        if (g_my_ask || !skill) return true;          // one at a time; the answer is on its way
        const Why why = Check(raid, performer, slot, target);
        if (why) {
            ActorSay(hero, "ddcoop_camp", WhyText(why));
            return true;
        }
        CampAskMsg m{};
        m.id = g_my_ask = ++g_ask_id;
        m.performer = guid;
        m.skill_id = At<unsigned>(skill, kSkill_Id);
        m.target = NeedsTarget(skill) && to ? ActorGuid(to) : 0;
        SendCampAsk(m);
        Logf("camp: asked the host to use a camping skill (hero %u on hero %u)", performer, target);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("camp: reading the camping skill raised an exception -- not used");
        return true;
    }
}

void ServeCampAsks(uintptr_t raid, uintptr_t display, CampPerformFn perform) {
    if (!g_ask_count || CurrentRole() != Role::Host || !raid) return;
    __try {
        if (display && At<int>(display, kDisplay_Popup) != 0) return;   // as for the host's own clicks
        ServeOne(raid, perform);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("camp: a guest's camping skill raised an exception");
    }
}

void PollCampAsk(int phase) {
    static bool told = false;
    if (phase != kPhaseSkills) told = false;
    if (CurrentRole() == Role::Host) {
        // Before the skills phase a request waits; after it, it is answered and dropped.
        if (phase >= 0 && phase < kPhaseSkills && phase > 0) return;
        while (g_ask_count && phase != kPhaseSkills) {
            const Ask a = g_asks[0];
            memmove(g_asks, g_asks + 1, sizeof(Ask) * --g_ask_count);
            Answer(a, kTooLate);
        }
        return;
    }
    if (CurrentRole() != Role::Guest || !NetPeerConnected()) { g_my_ask = 0; return; }
    if (phase == 0) g_my_ask = 0;
    if (phase != kPhaseSkills || told) return;
    __try {
        const uintptr_t raid = Raid();
        for (int i = 0; raid && i < PartySize(raid); ++i) {
            const uintptr_t h = PartyHero(raid, i);
            if (!h || SeatOf(ActorGuid(h)) != static_cast<int>(NetMyPlayer())) continue;
            told = ActorSay(h, "ddcoop_camp", "Click me to use my camping skills.");
            return;
        }
        told = true;                 // no hero of this player's in the party
    } __except (EXCEPTION_EXECUTE_HANDLER) { told = true; }
}

void OnPeerCampAsk(uint8_t from, const CampAskMsg& m) {
    if (CurrentRole() != Role::Host) return;
    const Ask a{m, from};
    int mine = 0;
    for (int i = 0; i < g_ask_count; ++i) mine += g_asks[i].from == from;
    if (mine >= 2 || g_ask_count >= 16) {   // a real guest sends one and waits
        Answer(a, kTooLate);
        return;
    }
    g_asks[g_ask_count++] = a;
}

void OnPeerCampAnswer(const CampAnswerMsg& m) {
    if (CurrentRole() != Role::Guest || m.id != g_my_ask) return;
    g_my_ask = 0;
    if (!m.why) { Logf("camp: the host used this player's camping skill"); return; }
    Logf("camp: the host did not use this player's camping skill -- %s", WhyText(m.why));
    __try { if (Raid()) Say(Raid(), m.performer, WhyText(m.why)); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

} // namespace ddc
