#pragma once
#include <cstdint>

// Struct offsets for Darkest.exe, build 2026-08-30 (19,339,776 bytes).
//
// EVERY VALUE HERE IS BUILD-SPECIFIC AND WILL MOVE WHEN THE GAME UPDATES.
// Function addresses are never hardcoded (see rtti.h / resolve.h), but field
// offsets have no equivalent trick -- they have to be re-derived. The previous
// attempt's offsets, taken from the 2025-07-10 build, had all moved:
//
//     field                  2025-07-10   2026-08-30
//     Battle override flag      0x1D3        0x1EB
//     Actor parked skill        0x880        0x8E0
//     definition -> class      0x1378       0x13F8
//     ActorCombatSkill stride   0x4E8        0x4F8
//
// So: re-derive after every game update, and let the runtime probe confirm them
// before anything writes. `VerifyOffsets` in battle_probe.cpp does that.
//
// Derivation: all of these are read straight out of the decompilation of
// Battle::GetMonsterAISelectSkill @ 0x14059d620, which is worth keeping open
// alongside this file (research/decomp/name_GetMonsterAISelectSkill.c).
//
// CONFIRMED against a live battle (2026-09-04, tutorial raid, two monster
// turns). battle_probe.cpp read every field below and the results were
// self-consistent:
//
//   battle=000001BBA09B1E38 stable across turns; actorIndex 1 then 3 with
//   distinct actor pointers; the actor -> definition -> class walk produced
//   name="skeleton_arbalist_A"; two skills whose pointers differ by exactly
//   0x4F8, confirming the stride; useParked/parked both 0 during normal play.
//
// One observation worth knowing: for these monsters the virtual "get
// definition" call returns the actor itself (defn == actor), so the class
// pointer is effectively Actor+0x13F8. The walk is still correct as written.

namespace ddc {
namespace off {

// ---- Battle ---------------------------------------------------------------
// uint: index of the actor whose turn it is, into the actor array below.
constexpr ptrdiff_t kBattle_CurrentActorIndex = 0xA0;

// Actor array. Entries are 0x18 bytes: { Actor* actor; ...; int skillIdOverride; }
// The override int sits at +0x10 within the entry and is the "bonus initiative
// combat skill id" path -- a second, id-based override we are not using.
// The live Battle, reachable without any hook.
//
// The state-machine dispatcher does not receive the battle as a parameter -- it
// reads a GLOBAL:
//     ppuVar8 = DAT_141179a08;
//     GetMonsterAISelectSkill(ppuVar8 + 0x913);   // 0x913 * 8 = 0x4898
//
// This matters because the mod's battle pointer previously came only from the
// monster-AI hook. Silencing that hook (by making monsters player-controlled)
// therefore blinded the mod completely: no battle pointer, no state polling, no
// controller table -- and the safety net that depended on them never armed.
//
// Reading the global removes that dependency entirely.
// The gate on Darkest::RaidInitProcessor::ProcessCheckAndApplyIfNecessary.
//
// That function returns immediately when this global is zero, which is the
// clearest available signal for whether a RaidInitProcessor INSTANCE exists at
// all outside a match. It matters because ReceiveData (rva 0x3D47A0) -- the
// engine's own party builder, and the piece actually worth reusing -- is a
// method: without a `this` there is nothing to call it on, and one would have to
// be fabricated, which is a far worse trade than calling a function.
constexpr ptrdiff_t kGlobal_RaidInitGate = 0x2A6E690;

// The engine's own network command sender.
//
// Every one of its message processors is fed through this one function:
//
//     RaidInitProcessor::SendData        (buffer, size, ...)
//     CombatInitRequestProcessor         (&msg, 3, 0)
//     PlayFabInitDataProcessor           (mem, size, 0)
//
// and each command begins with a uint16 id -- RaidInitProcessor writes 0x201.
// Hooking it shows what the engine's built-in PvP layer sends and when, which
// is how we find out whether any of it runs outside arena_mp.
constexpr ptrdiff_t kNetwork_SendCommand = 0x3608F0;

// The engine's own PvP message processors, all shaped ReceiveData(this, bytes,
// len). Registered in an ORDINARY single-player session -- the handler probes
// hook them in every run.
constexpr ptrdiff_t kProc_CombatAction        = 0x5B43F0;  // one combat action
constexpr ptrdiff_t kProc_BattleGameControl   = 0x5B45A0;  // victory/loss/defeat
constexpr ptrdiff_t kProc_RaidGameControl     = 0x616630;
constexpr ptrdiff_t kProc_CombatInitRequest   = 0x3F2CB0;
// void Darkest::ToMainMenu()
//
// Takes no arguments -- it reaches the Darkest singleton through the global --
// and FLUSHES SAVE DATA before returning to the front end (its lambda is typed
// on eFlushSaveDataResult). That makes it the right way to leave a campaign:
// the alternative, writing as_unload_campaign into the state global by hand,
// would tear the campaign down without persisting it first.
//
// Needed because the join must be REPEATABLE: a guest re-adopting the host
// campaign mid-session has to get back to the front end before it can load
// again.
constexpr ptrdiff_t kDarkest_ToMainMenu       = 0x3DCD10;

// "Use Steam storage" -- one byte that decides where saves live.
//
// FUN_1404142c0 (ClearSlot) builds the slot name with it:
//     pcVar1 = "steam_profile_%d";
//     if (DAT_14117bfe8 == 0) pcVar1 = "profile_%d";
// and UpdateStateInternal gates SteamInternal_ContextInit on the same byte.
//
// Zero it and saves become Documents\Darkest\profile_N: ordinary files on
// disk, which can be copied to the guest. Left set, the real saves live in
// Steam storage and are unreachable through the filesystem -- which is why
// every mirror this project made was invisible to the game.
constexpr ptrdiff_t kGlobal_UseSteamStorage  = 0x1190A3C;

// THE GAME'S WORKSHOP LIST, AND WHEN IT IS READY (decomp\addr_0x14038E340.txt,
// addr_0x14038E120.txt, addr_0x140384CD0.txt; 2026-10-10).
//
// Darkest::Start calls the user-services object's first virtual (FUN_14038e120 for
// Steam): it asks Steam for every subscribed Workshop item, requests each one's
// details -- an ASYNCHRONOUS Steam call -- and starts a thread (FUN_14038e340)
// that pumps Steam's callbacks until every item has answered. Only then does the
// thread move the items into the installed list (object+0x20) and set the byte at
// +0x39. A campaign loaded before that finds NO installed mods and loads without
// them, silently. The game's own menu is slow enough that a person never gets
// there first; the mod's automatic join is not.
//   DAT_14117d868  the user-services object (Steam's, or the default one)
//   DAT_141174b04  what SteamAPI_Init() returned (0 = no Steam, so no Workshop)
constexpr ptrdiff_t kGlobal_UserServices     = 0x118DFE8;
constexpr ptrdiff_t kGlobal_SteamInitOk      = 0x1185286;
constexpr ptrdiff_t kUserServices_UgcReady   = 0x39;

// StorageManager::SetDirectory(storage, slot, const char* campaignName)
//
// The single call that aims a read at a campaign. FrontEndDisplay::
// SetEnvelopesStates calls it once per save slot while building the list, and
// Darkest::LoadGameAndPickState calls it with the name at Darkest+1 immediately
// before loading -- so the same call decides both "what does the list show" and
// "what gets loaded".
constexpr ptrdiff_t kStorage_SetDirectory     = 0x247840;

// THE STATE MACHINE HAS THREE VARIABLES, NOT ONE.
//
// kGlobal_GameState is only where the game IS. Moving is done in
// Darkest::UpdateLogicInternal, which gates on two more:
//
//     switch (DAT_142a58e68) {              // transition phase
//     case 2:
//       if (DAT_142a590b8 != 1) break;      // "the load has finished"
//       if (FUN_1403eba90(&Darkest) == 0) break;
//       DAT_142a58e64 = DAT_142a58e5c;      // current <- pending
//
// as_load_campaign clears the load flag to 0 (under LOCK) before spawning its
// detached loader thread, and something on that thread sets it back. So a game
// parked in as_loading_screen_wait is not hung -- it is sitting in this gate,
// and these three say exactly which half of it has not been satisfied.
constexpr ptrdiff_t kGlobal_StatePhase        = 0x2A6E668;  // transition phase
constexpr ptrdiff_t kGlobal_PendingState      = 0x2A6E65C;  // state to move to
constexpr ptrdiff_t kGlobal_LoadComplete      = 0x2A6E8C0;  // 1 when loaded

// HOW A CAMPAIGN IS CHOSEN.
//
// Not by name. Darkest+1 holds the campaign's name, but it is the DESTINATION of
// a copy, not the input -- writing "steam_profile_6" there reads back fine and
// is then overwritten, and the load lands in steam_profile_0. That is index 0.
//
// Darkest::UpdateStateInternal, case 0x18 (state 24, as_fe_flow_finish):
//
//     plVar14 = DAT_141179770;                       // the front-end object
//     strncpy_s(&DAT_142a579f1, 0x80,
//               (char*)(*(int*)(plVar14 + 0x1dd4) * 0xc10 + plVar14[0x2ed]), -1);
//     if (strnlen(&DAT_142a579f1, 0x80) == 0)
//         strncpy_s(&DAT_142a579f1, 0x80, "default_profile", -1);
//
// So: an int SLOT INDEX indexes an array of fixed-size save records, and the
// record's first field is the name that then drives the load. Set the index and
// the engine names the campaign itself -- which is the shape of lever this
// codebase trusts, since case 0x18 is a state the front end genuinely passes
// through.
//
// The array is walked by NAME rather than assuming an order: slot i is only
// "ours" if the name at records + i*0xC10 is the one we want.
constexpr ptrdiff_t kGlobal_FrontEnd          = 0x118E030;  // holds a pointer
constexpr ptrdiff_t kFrontEnd_SelectedSlot    = 0x1DD4;     // int index
constexpr ptrdiff_t kFrontEnd_SaveRecords     = 0x1768;     // plVar14[0x2ed]
constexpr ptrdiff_t kSaveRecord_Stride        = 0xC10;
constexpr ptrdiff_t kSaveRecord_Name          = 0x000;      // "steam_profile_5"
constexpr ptrdiff_t kSaveRecord_Region        = 0x0C0;      // "Weald" by default
constexpr int       kSaveRecord_MaxScan       = 32;

// void Raid::MoveToArea(Raid* raid, Area* target)  -- FUN_140604910
//
// The move itself: it assigns raid[0xABA] = target (the current area), reads
// the target name at Area+0x18, and then calls Area::Enter. Driving THIS is
// more faithful than calling Area::Enter directly, which is only the arrival.
//
// The Raid object also appears at DAT_141179a08 (the battle dispatcher reads
// its battle at +0x4898), and this function uses +0x52C0 and +0x55D0.
constexpr ptrdiff_t kRaid_MoveToArea         = 0x613370;
constexpr ptrdiff_t kGlobal_Raid             = 0x118E2C8;
constexpr ptrdiff_t kRaid_CurrentArea        = 0xABA * 8;   // 0x55D0
// Area+0x18 is a short NUL-terminated name -- "rooH", "corG" -- and it reads
// IDENTICALLY on host and guest for the same room, from different heap
// pointers. That makes it the thing to put on the wire.
// The Raid's vector of Area pointers -- how a room NAME becomes an Area*.
//
// Found by letting the program point at it rather than by decompiling toward
// it: every area the party enters must be in the collection, so scanning the
// Raid object for a pointer to the area just entered finds the slot. Across a
// five-room walk the hits were contiguous and ordered --
//   rooA -> block+0x000   corA -> +0x008   rooB -> +0x010
//   corB -> +0x018        rooD -> +0x030
// while Raid+0x55D0 (the current-area field) matched every time and is not
// the collection.
// THE MOVE IS A SEQUENCE, NOT A CALL.
//
// Driving Raid::MoveToArea alone put the guest in the right room with an
// EMPTY one: the same room read count 2 / block allocated at Area+0xA8/+0xB0
// on the host and 0 / null on the guest, so there was nothing there to fight.
// And the count does not change across Area::Enter on either side, so the
// filling happens elsewhere in the move.
//
// Both UI move paths (0x761FD0 and 0x762590) do this instead:
//
//     x = Resolve(*(void**)area);   // 0x5A2FA0, reads a vector at +0x48
//     if (x) Prepare(x, 0);         // 0x618340, walks Raid+0x740..0x748
//     MoveToArea(raid, area);       // 0x613370  <- the only part we did
//     raid+0x55DC.. = the party tile coordinates, from the target area
//     raid+0x5646  = 1
constexpr ptrdiff_t kArea_PrepareResolve     = 0x5A2FA0;
constexpr ptrdiff_t kArea_Prepare            = 0x618340;
// "Where the party came from": the index of the area it left. Both of the engine's
// travel paths set it to *(current area + 0x18) right before Raid_MoveToArea
// (FUN_1407648c0, build 6AE4C882); the retreat walks the party out to that area
// (CampaignPartyRetreat reads Raid[0xABB]). Found 2026-12-29.
constexpr ptrdiff_t kRaid_CameFromIndex      = 0x55D8;
constexpr ptrdiff_t kArea_Index              = 0x18;
constexpr ptrdiff_t kRaid_PartyTileX         = 0x55DC;
constexpr ptrdiff_t kRaid_PartyTileFlag      = 0x5646;
// The step AFTER the move that both UI handlers make and the driven move did
// not:
//     raid+0x5646 = 1;
//     FUN_140501b00(*(void**)(raid + 0x5F38));
//
// Worth trying because the map is EMPTY at raid start on both machines --
// measured, 0 of 13 areas holding anything on each -- so rooms fill on
// arrival, and this is the only part of arrival still missing.
// (This build: 0x50DA40 is WaveLogic::PerformNextAction, by its own log string --
// the arrival step of every dungeon, and what spawns a Farmstead wave; wave_sync.)
constexpr ptrdiff_t kRaid_OnArrived          = 0x50DA40;
constexpr ptrdiff_t kRaid_ArrivalHook        = 0x5F38;   // holds the object

// The vector's end, alongside the begin at +0x740 -- confirmed by
// FUN_140609980 iterating exactly that pair.
constexpr ptrdiff_t kRaid_AreaVectorEnd      = 0x748;

constexpr ptrdiff_t kRaid_AreaVector         = 0x740;
// A bound, not a size: the real end pointer is presumably at +0x748, but a
// cap costs nothing and cannot walk off a corrupt length.
constexpr int       kRaid_AreaVectorMax      = 128;

constexpr ptrdiff_t kArea_Name               = 0x18;
constexpr ptrdiff_t kArea_Type               = 0x1C;

// void Area::Enter(Area* this, ...)
//
// The party arriving in a room or corridor -- the movement seam itself, not
// the UI that triggers it (Panel_Map::DrawMoveToRoom at 0x73EA70 is the
// click). Found from the RTTI name of a lambda declared inside it
// (TileContentList::EnterArea, vtable 0xEA7680) rather than from a symbol
// list, since the leaked one is for a different build.
//
// `this` is a POINTER, which means nothing on the other machine. Syncing
// movement needs a stable identifier for the area, and finding which field
// carries one is what the probe is for.
constexpr ptrdiff_t kArea_Enter               = 0x5A2600;

// void Party::OnRaidStart(bool, RaidStartParameters const*)
//
// The embark, as one call. RaidStartParameters names the dungeon, the quest and
// the seed -- everything that decides which raid a machine is standing in.
//
// NOT FROM function_names_merged.tsv. That file is merged with
// leaked_function_names.txt, whose addresses are for a DIFFERENT BUILD, and its
// entry for this function (1405efaa0) lands on data here -- F0 03 00 00 BA 09 --
// while its Hero::OnRaidStart lands mid-instruction on a cmovne. MinHook
// refused both, which is the only reason that went no further than a failed
// hook. Treat every address in that file as a hint, never a target.
//
// Anchored instead, the way everything else in this header is: the assert string
// "(pRaidStartParameters != nullptr)" sits at 140E97CF8, and the function
// referencing it takes (char, void*) -- a bool and a pointer -- and reports its
// source as state.raid\raid.cpp. That is this function.
constexpr ptrdiff_t kParty_OnRaidStart        = 0x60C480;

constexpr ptrdiff_t kRaidInit_SendData        = 0x3D3B50;  // serialise the party
constexpr ptrdiff_t kRaidInit_ReceiveData     = 0x3D47A0;  // rebuild it from bytes

// Where the game is -- the single global the whole engine switches on.
//
//     void Darkest::UpdateStateInternal(void) {
//         switch (DAT_142a58e64) { case 0xc: ... case 0x12: ... case 0x1b: ... }
//     }
//
// and Darkest::LoadGameAndPickState (FUN_1403d6ac0) is what decides the value it
// will next hold: 6 when darkest+0x1ce says the first room is special (straight
// into a raid), otherwise a value derived from the save's contents.
//
// This matters because the guest plays no campaign. It has no estate and no
// quest, so it cannot arrive anywhere by playing -- it has to be put there, and
// one global names the whole position.
constexpr ptrdiff_t kGlobal_GameState = 0x2A6E664;

// The -firstroombattle record, inside the Darkest singleton, written by
// Darkest::ParseArguments (rva 0x3CDFD0):
//
//     darkest + 0x8b                have_firstroombattle
//     darkest + 0x8d/0x9d/0xad/0xbd up to FOUR monster NAMES
//     darkest + 0x1ce               "the first room is special"
//     darkest + 0xf88               the save directory path
//
// Not a named encounter set -- a list of individual monsters. So the host can
// enumerate what it is actually fighting and the guest can be given the same
// list, which is what makes "drop the guest into this fight" expressible at all.
constexpr ptrdiff_t kDarkest_FirstRoomBattleFlag = 0x8B;
//
// STRIDE MEASURED, NOT INFERRED. The decompile shows writes at +0x8d, +0x9d,
// +0xad and +0xbd, which reads like four slots sixteen bytes apart. It is not:
// those are four 16-byte CHUNKS of one 64-byte buffer. Dumping the record from a
// process launched with three monsters showed
//
//     skeleton_common_A    at 0x8D
//     skeleton_militia_A   at 0xCD
//
// -- 0x40 apart, and the first name is 18 bytes long, which a 0x10 stride could
// not have held. Writing on the inferred stride would have run each name into
// the next slot.
constexpr ptrdiff_t kDarkest_FirstRoomMonster0   = 0x8D;
constexpr ptrdiff_t kDarkest_FirstRoomMonsterStride = 0x40;
constexpr size_t    kDarkest_FirstRoomNameMax    = 0x3F;   // 63 + NUL
constexpr int       kDarkest_FirstRoomMonsterCount  = 4;
constexpr ptrdiff_t kDarkest_FirstRoomSpecial    = 0x1CE;
constexpr ptrdiff_t kDarkest_SaveDirectory       = 0xF88;

// The unit under the cursor, inside the RaidDisplay.
//
// Targeting a hero used to be arithmetic on the mouse position -- the party was
// assumed to occupy 6%..46% of the window in four equal strips -- and it was
// wrong: a click meant for rank 4 arrived as rank 3. The engine never had to
// guess. The status bar reads "Bone Soldier  HP: 10/10" the instant the cursor
// crosses that skeleton, so the answer is already in memory.
//
// Found by watching, not by reading: the probe scanned the RaidDisplay each
// frame for pointers matching a known actor and logged only the ones that
// CHANGED. A left-to-right sweep of the party printed
//
//     RaidDisplay+0x1780 -> Junia (guid=4)     [leftmost, rank 4]
//     RaidDisplay+0x1780 -> Dismas (guid=3)
//     RaidDisplay+0x1780 -> Reynauld (guid=2)
//     RaidDisplay+0x1780 -> Barristan (guid=1) [rightmost, rank 1]
//     RaidDisplay+0x1780 -> Bone Rabble (guid=20) [monster]
//
// -- exactly the rank masks the controller table holds, and it tracks monsters
// too, which is what the monster-side target UI will need. +0x4128 mirrors it
// and +0x1770/+0x1778 look like the previous values.
constexpr ptrdiff_t kRaidDisplay_HoveredActor = 0x1780;

// HERO SPEECH (2026-12-29, hero_say.cpp). The game's own bark: RaidDisplay's
// float Bark(RaidDisplay*, Actor*, const char* key, bool skip_key_check,
// bool p5, const BarkParams* p6) queues a speech bubble over the actor and
// returns how long it shows. Found from its callers' string keys
// ("str_combat_wastingtime" at 0x5B3A65 passes skip=1, p5=1). The key becomes
// text through the localized-string map (std::map<uint hash, char[0x200]>,
// hash = h*0x35 + c over the key); the map's insert-or-get is what the lookup
// itself calls for a missing key ("error_not_localized", 0x440F44).
constexpr ptrdiff_t kRaidDisplay_Bark  = 0x770CF0;
constexpr ptrdiff_t kStrings_InsertGet = 0x441920;
constexpr ptrdiff_t kGlobal_StringMap  = 0x2A996B8;

// The single entry point of the hero panel-show sequence.
//
// Everything the raid UI does when a player turn begins hangs off one virtual
// call inside this function, so declining it during a player-controlled monster
// turn suppresses the whole family at once -- Show_Area, UpdatePropHighlights
// and whatever else it reaches -- instead of one crash at a time.
//
// It references no unique string, so it is addressed directly and its prologue
// is checked before the hook goes on.
constexpr ptrdiff_t kRaidDisplay_PrePanelShowInternal = 0x75BA90;

// The ONE place the state machine asks an actor "who controls you?".
//
// Slot 4 is asked 19 times in the battle state machine alone and more outside
// it. Answering "the player" everywhere made a monster run hero-only quirk and
// buff bookkeeping, which has no container on a monster:
//
//     EXCEPTION ACCESS_VIOLATION -- read address 0
//     at bs_before_turn_update_buff_duration, in Hero quirk code
//
// Only one of those sites decides between "ask the AI now" and "wait for a
// parked skill", and it is this one. Verified in machine code, not inferred:
//
//     140759b51  CALL qword ptr [RAX + 0x20]      <- the controller question
//     140759b54  MOV  R15,RAX                     <- what _ReturnAddress() sees
//     140759b57  TEST RAX,RAX
//     140759b5a  JZ   ...                          -> GetMonsterAISelectSkill
//     140759b60  CMP  byte ptr [RAX + 0x12a0],R12B -> the player branch
//
// A detour that compares its return address against this exactly changes that
// one branch and leaves all eighteen others, and everything outside the state
// machine, running the code the game shipped with.
constexpr ptrdiff_t kSlot4_ControllerCallReturn = 0x768B03;

// Chooses, inside the player branch, between the autobattle selector and
// waiting on the parked skill:
//
//     140759b8c  CMP byte ptr [0x142a57d28],R12B
//     140759b93  JZ  0x140759bab      ; zero -> read Actor+0x8E0 and WAIT
//     140759ba1  CALL 0x14059dfc0     ; non-zero -> autobattle answers now
//
// So a player-controlled actor only ever waits with this clear. The guest runs
// with -enable_autobattle for its heroes, which is expected to set it -- read
// and logged at runtime rather than assumed.
constexpr ptrdiff_t kGlobal_AutobattleFlag = 0x2A6D4A8;

constexpr ptrdiff_t kGlobal_BattleHolder = 0x118E2C8;   // RVA of the global
constexpr ptrdiff_t kBattleHolder_Battle = 0x4898;      // 0x913 * 8

constexpr ptrdiff_t kBattle_ActorArray = 0x20;

// The monster party INCLUDING corpses -- a std::vector<Actor*>.
//
// The actor array at 0x20 is initiative-ordered and holds only living
// combatants, so a corpse cannot be found there. That is why a corpse target
// could never be resolved by guid on the receiving machine: the host would
// attack Corpse(guid=22) and the guest, unable to find 22, kept its own target
// and hit something else entirely.
//
// Found by scanning the Battle object for a corpse pointer the mod had failed to
// resolve. Earlier notes wrote 0x38 off as "the monster party, constant all
// fight" -- correct, and precisely why it still contains the dead.
constexpr ptrdiff_t kBattle_MonsterPartyBegin = 0x38;
constexpr ptrdiff_t kBattle_MonsterPartyEnd   = 0x40;
constexpr ptrdiff_t kBattle_ActorArrayEnd = 0x28;   // begin/end pair, as 0x008/0x010 were in 2025
constexpr size_t    kBattleActorEntryStride = 0x18;
constexpr ptrdiff_t kBattleActorEntry_SkillIdOverride = 0x10;

// bool: when non-zero, GetMonsterAISelectSkill returns the skill parked on the
// actor instead of running the monster brain. This is the injection seam.
constexpr ptrdiff_t kBattle_UseParkedSkill = 0x1EB;

// Side flags either side of the override, per the previous attempt's observer.
constexpr ptrdiff_t kBattle_SideFlagB = 0x1EA;
constexpr ptrdiff_t kBattle_SideFlagA = 0x1EC;

// int32 index into the battle state name table (bs_none .. bs_count).
//
// FOUND EMPIRICALLY, and worth the detour it took. Predicting 0x268 + 0x18 =
// 0x280 from the other three fields' uniform +0x18 shift was WRONG -- it read
// -473573408. A scan of Battle+0x40..0x400 for an int32 that always stays in
// 0..bs_count and actually changes found exactly one plausible field: 0x288
// (65 changes over 1501 samples, versus 3-4 for the two runners-up). So the
// struct did not shift uniformly, and offsets between builds must be measured,
// not extrapolated.
constexpr ptrdiff_t kBattle_State = 0x288;
constexpr int kBattleStateCount = 0x33;   // bs_none .. bs_count

// ---- Actor ----------------------------------------------------------------
// ActorCombatSkill* -- read as actor[0x11C] in the decompilation, i.e. byte
// offset 0x11C * 8. Returned verbatim when kBattle_UseParkedSkill is set.
constexpr ptrdiff_t kActor_ParkedSkill = 0x11C * 8;   // 0x8E0

// Virtual slot 2 (vtable + 0x10): returns the actor's definition object.
constexpr int kActorVtbl_GetDefinition = 2;

// Virtual slot 5 (vtable + 0x28): returns the actor's stable uint32 id.
//
// CONFIRMED live: Barristan=1 Reynauld=2 Dismas=3 Junia=4 (heroes, roster
// order), Swine Prince=20 Wilbur=21 (monsters, separate range).
//
// This is NOT a field -- scanning Actor+0..0x1200 for a stable unique uint32
// found only heap pointers and the name string, because the value is computed
// on demand. Actor::ClearGuardByActorGuid(unsigned int) gives it away:
//     local_60 = (**(code **)(*param_1 + 0x28))(param_1);
// then compares the result to its argument.
//
// It is the wire identity. An array index cannot be: the same Swine Prince was
// index 3 and index 5 within one fight, because the actor array is
// initiative-ordered and initiative is re-rolled every round.
constexpr int kActorVtbl_GetGuid = 5;

// ---- definition / class ---------------------------------------------------
constexpr ptrdiff_t kDefn_Class = 0x1468;   // 0x13F8 before build 6AE4C882

// The class holds the skill array as a pair of pointers (begin, end).
constexpr ptrdiff_t kClass_SkillBegin = 0xBA8;
constexpr ptrdiff_t kClass_SkillEnd = 0xBB0;

// ---- ActorCombatSkill -----------------------------------------------------
constexpr size_t    kSkillStride = 0x500;   // 0x4F8 before build 6AE4C882 (skill +8 between 0x3D8 and 0x440)
constexpr ptrdiff_t kSkill_Id = 0x4C;        // int, a hashed id
// bool. NOT 0x3AC: the dword at 0x3AC reads 0x01000000, so the flag is the
// high byte. Reading 0x3AC as a char always gave 0, which is why early logs
// showed needs_targets=0 for every skill.
constexpr ptrdiff_t kSkill_NeedsTargets = 0x3AF;

// Rank masks. CONFIRMED live (2026-09-04): bit N set means rank N+1.
//
//   skeleton_arbalist_A in rank 4 -> actor mask 0x8
//   skeleton_arbalist_A in rank 3 -> actor mask 0x4
//   skill[0] (ranged)  launch mask 0xC  = ranks 3-4
//   skill[1] (Bayonet Jab, melee) launch mask 0x3 = ranks 1-2
//
// legal  <=>  (skill launch mask & actor rank mask) != 0
//
// The engine picked skill[0] on both turns, the only legal one. This is also
// why forcing skill[1] made the monster announce Bayonet Jab and then do
// nothing: 0x3 & 0x8 == 0, so it had nowhere to launch from. Skill legality
// can therefore be computed by the mod, which is what a remote player's UI
// needs in order to offer only valid choices.
constexpr ptrdiff_t kSkill_LaunchRankMask = 0x3A4;
constexpr ptrdiff_t kActor_RankMask = 0x211 * 8;   // 0x1088 (0x1018 before build 6AE4C882)

// Current HP, a FLOAT. From Actor::ApplyHealthDamageInternal, which does
// literally this:
//     fVar19 = *(float *)(param_1 + 0x207);
//     *(float *)(param_1 + 0x207) = fVar19 - damage;
// param_1 is longlong*, so the index scales by 8 -- the same convention as the
// rank mask two fields earlier.
//
// Needed because every sync check so far compared DECISIONS, not OUTCOMES. Two
// battles can agree on every skill and every target and still disagree about the
// damage they did, which is exactly what "health differs" was reporting.
constexpr ptrdiff_t kActor_CurrentHp = 0x215 * 8;  // 0x10A8, float (0x1038 before build 6AE4C882)

// Ranks this skill can HIT, same bit convention. CONFIRMED live by dumping the
// struct neighbourhood during real monster turns; the values match what the
// units visibly do:
//
//   skeleton_militia_A  [0] launch 0x7 (1-3) target 0x7 (1-3)  melee
//   skeleton_militia_A  [1] launch 0x8 (4)   target 0x3 (1-2)
//   skeleton_arbalist_A [0] launch 0xC (3-4) target 0xE (2-4)  ranged shot
//   skeleton_arbalist_A [1] launch 0x3 (1-2) target 0x3 (1-2)  Bayonet Jab
//
// Together with the launch mask this is the whole legality model a remote
// player's UI needs: which skills this monster may use, and which enemy ranks
// each of those skills may be pointed at.
constexpr ptrdiff_t kSkill_TargetRankMask = 0x3A8;

// Number of skills = (SkillEnd - SkillBegin) / kSkillStride.
inline size_t SkillCount(uintptr_t begin, uintptr_t end) {
    return (begin && end && end > begin) ? (end - begin) / kSkillStride : 0;
}

// --- hero skills -----------------------------------------------------------
//
// Heroes do NOT keep skills where monsters do. The monster walk is
// actor -> GetDefinition -> +0x13F8 class -> +0xBA8 array, and it fails for
// heroes -- which is why every hero decision logged index=-1 and why an id, not
// an index, went on the wire.
//
// Recovered from Hero vtable slot 12 (FUN_1405c0e00), the engine's own skill
// lookup. Heroes use a TWO-LEVEL structure, slot then upgrade level:
//
//     outer = *(Actor + 0x12B0)
//     slots = [*(outer + 0xBD0) .. *(outer + 0xBD8))    0x18 per entry
//     inner = slots[i]                                   a nested vector
//     skill = inner_begin + level * 0x508
//
// Note the stride is 0x508 here, NOT the 0x4F8 monsters use. Same Skill+0x4C id
// field though, so a skill can still be matched by id.
constexpr ptrdiff_t kActor_HeroSkillOuter = 0x1320;   // 0x12B0 before build 6AE4C882
constexpr ptrdiff_t kHeroOuter_SlotsBegin = 0xBD0;
constexpr ptrdiff_t kHeroOuter_SlotsEnd   = 0xBD8;
constexpr size_t    kHeroSlotStride       = 0x18;   // a std::vector header per slot
constexpr size_t    kHeroSkillStride      = 0x510;  // one entry per upgrade level (0x508 before 6AE4C882)
// The hero's upgrade LEVEL per skill slot: level(slot s) = *(*(Hero+0x1370) + s*4),
// as FUN_1405c86c0 (the engine's combat skill list) reads it. Hero+0x1358/+0x1360 is
// the vector of SELECTED slot numbers.
constexpr ptrdiff_t kHero_SkillLevels     = 0x13E0;   // 0x1370 before build 6AE4C882

} // namespace off

} // namespace ddc
