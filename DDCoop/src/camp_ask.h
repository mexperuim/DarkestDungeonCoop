#pragma once
#include <cstdint>

namespace ddc {

// GUESTS USE THEIR OWN HEROES' CAMPING SKILLS (2026-12-29). The guest clicks in the game's
// own camp screen; where the game would perform the skill, the guest's mod asks the host
// instead. The host checks the request, performs it once, and every game follows the host's
// skill as before (camp_probe.cpp). Every request is answered. camp_ask.cpp.

// Guest: may this left press (window pixels) reach the game although input is held? Only
// in the campfire's skills phase, only on the hero's skills and on the heroes.
bool CampClickAllowed(int x, int y);

// Called by the PerformCampingSkill hook. Guest: the click becomes a request; true = the
// game must not perform it here. Host: true = its own click is not possible any more
// (another player's skill spent the respite between its two clicks).
bool CampSkillIntercept(uintptr_t raid, uint32_t performer, int32_t slot, uint32_t target);

// Host, in the campfire's own update during the skills phase: does the next request.
// perform() runs the skill the way the host's own click does.
using CampPerformFn = void (*)(uintptr_t raid, uint32_t performer, int32_t slot, uint32_t target);
void ServeCampAsks(uintptr_t raid, uintptr_t display, CampPerformFn perform);

// Per frame, with the camp's phase (0: not camping): answers what can no longer be done, and
// tells a guest once that its heroes' skills are its own.
void PollCampAsk(int phase);

struct CampAskMsg;
struct CampAnswerMsg;
void OnPeerCampAsk(uint8_t from, const CampAskMsg& m);
void OnPeerCampAnswer(const CampAnswerMsg& m);

// Host's choice ([coop] guest_camp, on by default): guests may use camping skills.
bool GuestsMayCamp();
void SetGuestsMayCamp(bool on);

} // namespace ddc
