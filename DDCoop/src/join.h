#pragma once

namespace ddc {

// Put the guest inside the host's game, without a human driving it.
//
// The guest has no campaign of its own and never picks one: it connects, receives the
// host's save (save_transfer.h) and loads it by itself.
//
// Loading a campaign is a chain of states of the app machine (game_state.h):
//
//     24  as_fe_flow_finish      the front end is done
//      1  as_process_profile     CreateCampaignSystems + LoadProfile()
//      2  as_load_campaign       spawns a detached "load_campaign" thread
//     18  as_town_visit_start -> 19 as_town_visit_update, the Hamlet
//
// State 1 takes no argument naming a profile: the profile has been selected by then. So a
// guest at the menu, with the received slot selected, is put on the same road the engine
// walks itself.
//
//   mode = 0  not following (LeaveToMainMenu, or before Join is pressed)
//   mode = 1  follow: load whenever the host is in a campaign and its save is here
//   mode = 2  load at the menu without waiting for another player (JoinHostAutoload)
void InstallJoin(int mode, int join_state, int profile);

// Load the host's campaign again, mid-session (a new save has arrived).
//
// Leaving a loaded campaign asks for as_unload_campaign and lets UpdateStateInternal tear
// it down at its own safe point. NOT by calling Darkest::ToMainMenu: from the per-frame poll
// that frees the campaign while the rest of the same frame still uses it, and crashes.
void RequestRejoin(const char* why);
// This guest has been told to reload the host's campaign and has not left yet.
bool RejoinPending();
// One log line: how far the game's own Workshop list has got (see dd_offsets.h).
void LogWorkshopState(const char* when);
// The panel's Join button: follow the host's campaign from now on.
void JoinSetMode(int mode);
// The host's campaign cannot be loaded here (it could not be saved, or a DLC is missing): stop
// following, so that nobody waits for this game. JoinCanLoad: a campaign has arrived that can.
void JoinCannotLoad();
void JoinCanLoad();
// Is this game following the host's campaign (Join pressed, not left since)?
bool JoinFollowing();

// Leave the host's campaign and stop following, without quitting the game.
//
// The guest's dungeon input is held so it cannot wander off on its own, which
// also takes away the one command it genuinely needs. This asks the engine for
// as_unload_campaign from a settled state -- the same route a re-sync uses --
// and turns joining off, so the guest lands at its own main menu and stays
// there until Join is pressed again.
void LeaveToMainMenu();
// Which co-op slot holds the host's campaign; set when its save arrives. Until
// then the guest does not load anything.
void JoinSetProfile(int profile);
// The profile_N this game has loaded (-1 outside a campaign).
int CurrentCampaignSlot();
// DEVELOPER TEST ONLY ([diag] host_autoload=1): the host loads its own slot
// at the menu by itself, so a whole host -> guest session can run by itself.
void JoinHostAutoload(int host_profile);

// Every frame, on the game thread -- the same thread the state machine runs on,
// so a write here cannot land in the middle of its switch.
void PollJoin();

} // namespace ddc
