#pragma once

namespace ddc {

// Put the guest inside the host's game, without a human driving it.
//
// THE SHAPE WE ARE AFTER. The host hosts: it plays its own campaign, normally,
// and is not asked to do anything on the mod's behalf. The guest JOINS. It has
// no campaign of its own and never picks one -- it should connect, receive the
// host's game, and arrive there.
//
// WHAT WAS IN THE WAY. The guest could be given the host's campaign (a copied
// profile is proven to produce identical parties AND identical actor guids --
// nothing else has), but not told to LOAD it. Loading meant a person clicking a
// save slot, which is not joining a game, and which put a real save one misclick
// away. The launcher's -Mirror is that gap papered over: it copies before launch,
// so it has to guess the campaign before the host has even chosen one.
//
// THE WAY IN. Loading a campaign is two states of the app machine, and the mod
// already watches the global they live in:
//
//     24  as_fe_flow_finish      the front end is done
//      1  as_process_profile     CreateCampaignSystems + LoadProfile()
//      2  as_load_campaign       spawns a detached "load_campaign" thread
//     18  as_town_visit_start -> 19 as_town_visit_update, the Hamlet
//
// That chain was read live on the host, arriving in the Hamlet 6 seconds after
// the click. State 1 takes no argument naming a profile: -profile N has already
// selected one by then. So a guest launched onto the right profile can be put
// into its campaign by entering state 1 -- the same road the engine walks
// itself, which is the only kind of lever this codebase trusts.
//
// STATUS: THIS IS THE EXPERIMENT, NOT THE ANSWER. Writing the state global has
// been rejected once before on evidence, though under labels now known to be
// wrong (state 2 was recorded as "front end"; it is the campaign loader). So it
// is off by default and reports what happens either way.
//
//   join_mode = 0  off
//   join_mode = 1  join when the peer enters a campaign
//   join_mode = 2  self-test: join alone, no host needed, so this can be
//                  measured without asking anyone to sit and play
void InstallJoin(int mode, int settle_ms, int join_state, int profile);

// Adopt the host campaign again, mid-session.
//
// The join used to fire once and never again, which made every kind of
// re-synchronisation impossible: a guest could not pick up a campaign created
// after it launched, and could not re-adopt one the host had since played. It
// also meant a single REFUSAL was permanent -- a guest that started before the
// host's campaign existed gave up for good.
//
// Leaving a loaded campaign asks for as_unload_campaign and lets
// UpdateStateInternal tear it down at its own safe point.
//
// NOT by calling Darkest::ToMainMenu, which was the first attempt and killed the
// guest 125ms later: this runs from the per-frame poll at the start of
// UpdateLogicInternal, so ToMainMenu freed the campaign and the rest of that
// same frame walked the freed structures. The crash chain named
// UpdateLogicInternal itself.
void RequestRejoin(const char* why);
// This guest has been told to reload the host's campaign and has not left yet.
bool RejoinPending();
// One log line: how far the game's own Workshop list has got (see dd_offsets.h).
void LogWorkshopState(const char* when);
// The panel's Join button: follow the host's campaign from now on.
void JoinSetMode(int mode);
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
// at the menu by itself, so a whole host -> guest session can run unattended.
void JoinHostAutoload(int host_profile);

// Every frame, on the game thread -- the same thread the state machine runs on,
// so a write here cannot land in the middle of its switch.
void PollJoin();

} // namespace ddc
