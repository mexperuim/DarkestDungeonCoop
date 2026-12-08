#pragma once
#include <cstdint>

namespace ddc {

// Player 2 commanding the monsters.
//
// Everything up to now proved the PIPELINE: the guest's AI decided, the decision
// crossed the wire, and the host reproduced it exactly. But nobody was choosing.
// This is what makes it a game rather than two synchronised simulations.
//
// Darkest Dungeon has no monster-command UI to hook -- monsters have never been
// player-controlled, so there is no widget, no skill bar, nothing to repurpose.
// Rather than build one, this uses the keyboard directly: on a monster's turn the
// player presses a number for the skill, then a number for the target rank.
//
// Deliberately NOT routed through SDL_PollEvent, even though the input gate
// already owns that seam. The choice has to be made from inside the decision
// hook, and while that hook is blocked the game is not calling SDL_PollEvent at
// all -- so an SDL-based read would wait forever for events that cannot arrive.
// GetAsyncKeyState reads the keyboard regardless of who is pumping messages.
//
// Gated on the window being in the foreground, so keys typed into the other
// instance (or anywhere else) are never mistaken for commands.
void InstallMonsterControl(int enabled);

// Where the hero party sits horizontally, as fractions of the window width.
// Clicking is mapped to a rank by geometry, so this is the one thing that has to
// be calibrated against the actual battle layout.
void SetPartyBand(double left_pct, double right_pct);

bool MonsterControlEnabled();

// --- pre-selection --------------------------------------------------------
//
// Ask BEFORE the turn arrives, not at the moment the engine demands an answer.
//
// The engine's skill selector is synchronous: it calls, and a skill pointer must
// come back immediately. That is why the prompt blocked -- not because blocking
// was needed, but because the answer did not exist yet. A paused game then stops
// rendering, stops pumping Windows messages and stops servicing the socket, and
// each of those had to be taken over by hand. The panel asking the question
// could not even draw, because drawing needs the frame loop the block had
// stopped.
//
// Initiative order is readable, so the monster acting NEXT is known. Asking
// during the previous action's animation -- while the game runs normally and the
// UI works -- means the answer is already queued when the turn arrives and the
// selector returns instantly.
//
// Nothing new is written to the engine and nothing returns null: the detour
// still hands back a skill pointer exactly as before. Only the moment the answer
// was collected changes. A turn still unanswered when it comes waits, with no clock, for the panel
// (WaitForPanelAnswer) -- the old 60 s keyboard prompt is gone (2026-10-22).

// Called once per frame while the game is RUNNING. `next_guid` is the monster
// this side is about to be asked about, 0 if none.
void MonsterControlTick(unsigned next_guid, const char* name, unsigned rank_mask,
                        int skill_count, unsigned legal_mask);

// A monster turn that reached the AI selector instead of waiting in the engine's
// skill selection: block (no clock) until the player answers it through the panel
// or keys. True when an answer is queued for it (TakeQueuedDecision); false when
// auto-battle is on and the game plays it.
bool WaitForPanelAnswer(unsigned guid, const char* name, int skill_count, unsigned legal_mask);

// Consume a decision queued for this actor. False if nothing was queued for it.
bool TakeQueuedDecision(unsigned guid, int* skill_index, int* target_rank, bool* ally = nullptr);

// Poll input for a question already being asked, without re-predicting.
//
// Callable from inside a blocking wait, where the frame tick is not running.
// Pre-selection only worked while the guest was free-running -- and the guest
// spends most of a battle BLOCKED in the turn gate waiting for the host's hero
// decisions. That is precisely the dead time the player should be using to
// answer their own monsters, so the gate has to keep the question live.
void MonsterControlPollInput();

// Is there already an answer waiting for this monster?
bool HasQueuedDecision(unsigned guid);

// The same two choices the keyboard makes, for a panel to call: pick a skill,
// then pick a target rank. Same rules -- an illegal skill is refused, because it
// would execute nothing and leave the other player waiting forever.
// Both return false if the choice was not accepted.
bool MonsterControlUiPickSkill(int index);
bool MonsterControlUiPickTarget(int rank, bool ally = false);
// The panel, every frame: the ally ranks the chosen skill may aim at (0 = not an
// ally skill, or nothing chosen). A click on one of those allies in the battle, or
// its number key, then picks it.
void MonsterControlSetAllyTargets(unsigned mask);

// Hand the asked monster's turn to the game's own AI (nothing it has is usable).
// Queued as skill index kLetGameChoose.
constexpr int kLetGameChoose = -2;
bool MonsterControlUiLetGameChoose();

// Pass the asked monster's turn (the engine's own pass: a move to the rank it
// already holds). Queued as skill index kPassTurn.
constexpr int kPassTurn = -3;
bool MonsterControlUiPass();

// Auto-battle on the guest: every monster turn goes to the game's own brain.
bool MonsterAutoBattle();
void SetMonsterAutoBattle(bool on);

// Which skill is chosen for the monster being asked about, -1 while still
// choosing. Lets a panel show the two steps.
int MonsterControlChosenSkill();

// The monster currently being asked about, 0 if none, and a way to abandon it.
//
// A question can outlive its subject: a monster can DIE between being asked
// about and its turn arriving. The half-made choice then stuck to a corpse --
// the sticky mid-choice rule that stops the prediction wandering also stopped it
// ever moving on -- so no live monster was ever asked about again, their turns
// hit the blocking prompt showing a dead creature's name, and the timeout handed
// them to the AI. That is "killed an enemy with a turn queued and it autofought".
unsigned MonsterControlAskingGuid();
void MonsterControlCancelAsking();

// Discard a queued answer for an actor that will never act on it.
void MonsterControlForgetQueued(unsigned guid);

// Drop every queued answer whose monster is not in `live_guids`.
//
// A COMPLETED answer leaves no question behind, so cancelling the question does
// not cover it: kill a monster you had already answered for and its decision
// sits in the queue forever, eventually filling it.
void MonsterControlPruneQueued(const unsigned* live_guids, int count);

} // namespace ddc
