// game_state.cpp -- watch the one global that says where the game is.

#include "game_state.h"
#include "mem.h"
#include "wave_sync.h"

#include <windows.h>
#include <climits>
#include <cstring>

#include "battle_probe.h"
#include "coop_slots.h"
#include "guid_map.h"
#include "join.h"
#include "controller.h"
#include "dd_offsets.h"
#include "log.h"
#include "storage_mode.h"
#include "movement.h"
#include "frame_hook.h"
#include "net.h"
#include "sync_barrier.h"
#include "tile_fight.h"

namespace ddc {
namespace {

bool g_enabled = false;
uintptr_t g_base = 0;
int g_last = INT_MIN;
unsigned long g_changes = 0;

// THE ENGINE'S OWN NAMES, not ours.
//
// This table used to be guesses fitted to an observed trail, and several were
// wrong in ways that mattered -- state 2 was labelled "front end" when it is
// as_load_campaign, the state that LOADS A CAMPAIGN. Mislabelling the join
// primitive as scenery is exactly the kind of error that sends work in the
// wrong direction, so the names now come from the binary.
//
// Darkest::UpdateStateInternal ends with
//
//     local_408 = (&PTR_s_as_none_140dc5060)[DAT_142a58e64];
//
// -- a pointer table indexed by the state global itself, 28 entries at rva
// 0xDD53B0. These are those entries, read out of the image. The trail we watched
// live reads back exactly, which is the check that the table is the right one:
//
//     23 -> 24 -> 1 -> 2       fe_flow_update, fe_flow_finish, process_profile,
//                              load_campaign          <- booting INTO a campaign
//     19 -> 20 -> 6 -> 25 -> 7 -> 8    embarking, down to raid_update
//     8 -> 9 -> 11 -> 12       raid_update .. raid_results_finish
//     12 -> 18 -> 19           back to town, then the Hamlet
const char* GuessName(int state) {
    switch (state) {
        case 0:  return "as_none";
        case 1:  return "as_process_profile -- reads the save off disk";
        case 2:  return "as_load_campaign -- LOADS A CAMPAIGN (async thread)";
        case 3:  return "as_unload_campaign";
        case 4:  return "as_restart";
        case 5:  return "as_raid_load";
        case 6:  return "as_raid_start";
        case 7:  return "as_raid_start_done_loading";
        case 8:  return "as_raid_update -- IN THE RAID, battles run here";
        case 9:  return "as_raid_finish";
        case 10: return "as_raid_results_start";
        case 11: return "as_raid_results_update";
        case 12: return "as_raid_results_finish";
        case 13: return "as_end_game_sequence";
        case 14: return "as_game_over_start";
        case 15: return "as_game_over_update";
        case 16: return "as_game_over_finish";
        case 17: return "as_raid_result_to_town_transition";
        case 18: return "as_town_visit_start";
        case 19: return "as_town_visit_update -- THE HAMLET";
        case 20: return "as_town_visit_finish -- embarking";
        case 21: return "as_load_boot_assets";
        case 22: return "as_fe_flow_start";
        case 23: return "as_fe_flow_update";
        case 24: return "as_fe_flow_finish";
        case 25: return "as_loading_screen_wait";
        case 26: return "as_play_pre_raid_video";
        case 27: return "as_play_post_raid_video";
        default: return "?";
    }
}

} // namespace

// Defined below, next to the reasoning for it.
void LogCampaignBeingLoaded();

void InstallGameStateProbe(int enabled) {
    g_enabled = enabled != 0;
    if (!g_enabled) return;
    g_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    Logf("game-state probe ON  watching [0x%llX] -- the global "
         "Darkest::UpdateStateInternal switches on (read-only)",
         static_cast<unsigned long long>(off::kGlobal_GameState));
}

namespace {

// A fight is on its way into this guest: the host's fight tile waits to be
// replayed here (or the move in front of it does), or this game's own battle is
// being built -- created, before its screen transition (states 1-4).
bool GuestFightOnItsWay() {
    if (TileFightOnItsWay() || AreaMoveOnItsWay()) return true;
    if (WaveFollowPending()) return true;       // the Farmstead's next wave, rolled here too
    const int bs = OwnBattleState();
    return bs >= 1 && bs <= 4;
}

} // namespace

void PollGameState() {
    if (!g_enabled || !g_base) return;
    int state = 0;
    if (!SafeRead(g_base + off::kGlobal_GameState, &state)) return;
    // Report on CONNECT as well as on change.
    //
    // A guest that boots and then sits still changes state only during startup
    // -- before the socket exists -- so it reported nothing at all, and the host
    // read "has never said anything" for the whole session. That was harmless
    // only by luck: the safe default happened to be the right answer. A peer
    // that never speaks is indistinguishable from one in trouble, so say
    // something as soon as there is somewhere to say it to.
    // EVERY connection, not "connected at all": with several guests a second one
    // arriving 134 ms after the first heard nothing for six minutes, and its join
    // waited all that time for the host to say where it was.
    static unsigned announced_for = 0;
    static int last_in_battle = -1;
    const bool connected = NetPeerConnected();
    const bool first_since_connect = connected && announced_for != NetConnectCount();

    // The battle flag moves independently of the state value: state 8 covers
    // both walking a corridor and fighting in it, and "is the peer in a fight"
    // is the question the turn gate depends on.
    const int in_battle = BattleIsLive() ? 1 : 0;
    const bool battle_changed = (in_battle != last_in_battle);
    last_in_battle = in_battle;
    static unsigned long last_clock = 0;
    const unsigned long clock = DecisionClock();
    const bool clock_changed = (clock != last_clock);
    last_clock = clock;
    static unsigned last_acting = 0;
    const unsigned acting = CurrentActingGuid();
    const bool acting_changed = (acting != last_acting);
    last_acting = acting;
    // What this machine is doing about the turn -- and, while it is deciding or
    // waiting, every message that has moved since the last report: the others
    // judge a stuck turn from a report that has counted everything (net.h).
    static int last_turn = -1;
    static uint32_t stamp_sent = 0;
    const uint8_t turn = CurrentTurnReport();
    const bool turn_changed = (turn != last_turn);
    last_turn = turn;
    // A guest outside the host's fight says whether one is on its way here
    // (net.h GameStateMsg.arriving), and -- while the host fights and this game
    // does not -- counts every message too, so the host can tell "not here yet"
    // from "never coming" (battle_probe.cpp CheckPlayersInFight).
    const bool guest = CurrentRole() == Role::Guest;
    static int last_arriving = -1;
    const int arriving = (guest && !in_battle && GuestFightOnItsWay()) ? 1 : 0;
    const bool arriving_changed = (arriving != last_arriving);
    last_arriving = arriving;
    const bool outside_hosts_fight = guest && !in_battle && PeerInBattle();
    const uint32_t stamp = NetTrafficStamp();
    const bool traffic = ((turn != kTurnBusy || outside_hosts_fight) && stamp != stamp_sent);
    static int last_following = -1;
    const int following = (CurrentRole() != Role::Guest || JoinFollowing()) ? 1 : 0;
    const bool following_changed = (following != last_following);
    last_following = following;
    // The host says when it is standing still for a player who is loading, so the
    // other guests stand still with it (sync_barrier.cpp).
    static int last_held = -1;
    const int held = (CurrentRole() == Role::Host && BarrierHolding()) ? 1 : 0;
    const bool held_changed = (held != last_held);
    last_held = held;

    if (state == g_last && !first_since_connect && !battle_changed && !clock_changed &&
        !acting_changed && !turn_changed && !traffic && !following_changed &&
        !held_changed && !arriving_changed) return;

    // Log only a real move. Reaching here for a connect or a battle-flag flip
    // is a reason to SEND, not a reason to claim the game went somewhere.
    if (state != g_last) {
        if (g_last == INT_MIN) {
            Logf("game state = %d (0x%X) %s  -- starting position", state, state,
                 GuessName(state));
        } else {
            ++g_changes;
            Logf("game state %d (0x%X) -> %d (0x%X) %s   [change #%lu]",
                 g_last, g_last, state, state, GuessName(state), g_changes);
        }
        // Entering as_process_profile is the moment a campaign is chosen, so it
        // is the moment to say which one.
        if (state == 1) LogCampaignBeingLoaded();
        g_last = state;
        // One game per campaign folder (coop_slots.h): taken when a campaign is
        // loaded, given back at the menu.
        if (state >= 22 && state <= 24) {
            SaveSlotOnMenu();
        } else if (CurrentCampaignSlot() >= 0) {
            SaveSlotOnLoad(CurrentCampaignSlot());
        }
    }

    // Tell the other side where we are. BOTH directions.
    //
    // This started host-only, because only the guest needed somewhere to look
    // while it waited. Then the host stalled in a fight: its monsters are the
    // guest's to command, so they claimed their turns and waited for a decision
    // -- from a guest that was sitting at its title screen watching, and could
    // never send one. The turn waited forever.
    //
    // The host cannot avoid that without knowing whether the guest is actually
    // in a battle, which is precisely what this message carries. So it flows
    // both ways: reported, never obeyed, but now each side can tell when the
    // other is in no position to answer.
    if (connected) {
        announced_for = NetConnectCount();
        GameStateMsg m{};
        m.state = state;
        m.in_battle = static_cast<uint8_t>(in_battle);
        m.turn = turn;
        m.following = static_cast<uint8_t>(following);
        m.held = static_cast<uint8_t>(held);
        m.arriving = static_cast<uint8_t>(arriving);
        stamp_sent = stamp;
        m.decision_clock = static_cast<uint32_t>(clock);
        m.battle_start_clock = static_cast<uint32_t>(BattleStartClock());
        // IN THE HOST'S NUMBERING, like every other guid on the wire. Monsters are
        // numbered per machine, so the raw local guid made the two sides compare
        // different numbers for the SAME monster: the host waited on its 415 while
        // the guest played its 417 (the same creature, already paired by the guid
        // map), and the stall check called it 'the fights have parted' and forced a
        // rejoin mid-fight -- a player lost their monster turn to it.
        m.acting_guid = ToWireGuid(acting);
        SendGameState(m);
    }
}

// Name the campaign being loaded, every time a load starts.
//
// WHY THIS IS WORTH A LOG LINE. The save-slot list contains every profile on the
// machine, including old campaigns whose mods are no longer installed. Loading
// one of those fails inside StorageManager::TransferFile with "didn't read whole
// file?" -- and from the outside that is indistinguishable from the co-op
// campaign being damaged. It cost a round of blaming the wrong thing: the host's
// profile_4 turned out to be byte-identical to its backup and had loaded
// correctly minutes earlier.
//
// Darkest::LoadGameAndPickState reads the campaign's name as a C string at
// Darkest+1, so it can simply be reported when the load begins. Then the log
// says which campaign was actually chosen instead of leaving it to be inferred.
void LogCampaignBeingLoaded() {
    const uintptr_t darkest = DarkestInstance();
    if (!darkest) {
        Logf("load: a campaign load started, but the Darkest singleton is not "
             "known yet -- cannot say which campaign");
        return;
    }
    char name[132] = {};
    const uintptr_t field = darkest + 1;
    if (IsBadReadPtr(reinterpret_cast<void*>(field), sizeof(name) - 1)) return;
    __try {
        memcpy(name, reinterpret_cast<const void*>(field), sizeof(name) - 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    name[sizeof(name) - 1] = 0;
    for (size_t i = 0; i < sizeof(name) - 1; ++i) {
        if (!name[i]) break;
        if (name[i] < 0x20 || name[i] > 0x7E) { name[i] = 0; break; }
    }
    RefuseSteamCampaign(name);
    Logf("load: LOADING CAMPAIGN \"%s\"  (profile_<this> is the save directory; "
         "if this is not the co-op campaign, that is the wrong slot and not a "
         "damaged save)",
         name[0] ? name : "<nothing selected -- a NEW game>");
}

const char* GameStateName(int state) { return GuessName(state); }

const char* GameStateInWords(int state) {
    if (state == 8) return "in the dungeon";
    if (state == 19) return "in the Hamlet";
    if (state == 20) return "setting out on an expedition";
    if (state >= 9 && state <= 12) return "looking at the expedition's results";
    if (state == 17 || state == 18) return "going home to the Hamlet";
    if (state >= 13 && state <= 16) return "at the end of the campaign";
    if (state >= 21 && state <= 24) return "in the main menu";
    return "loading";
}

int CurrentGameState() {
    if (!g_base) return -1;
    int state = 0;
    if (!SafeRead(g_base + off::kGlobal_GameState, &state)) return -1;
    return state;
}

} // namespace ddc
