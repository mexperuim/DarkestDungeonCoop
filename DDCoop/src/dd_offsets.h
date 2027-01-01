#pragma once
#include <cstdint>

// EVERY ADDRESS AND STRUCT OFFSET THE MOD USES, for one build of Darkest.exe (game_version.cpp says
// which).
//
// They all move when the game updates; docs/GAME-UPDATE.md says how they are carried over. This is
// the only file where they are allowed (tools/check_source.py stops the build otherwise). What can
// be found at run time -- by a unique string or a class name -- is not here: see resolve.h and
// rtti.h.
//
// Many of the fields below were read out of the decompilation of Battle::GetMonsterAISelectSkill
// and confirmed in a live fight. For monsters the virtual "get definition" call returns the actor
// itself, so the class pointer is effectively the actor plus the definition's class offset.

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
// In the game's Steam start-up (0x386660), once Steam's services exist: "use Steam storage = 1",
// mov byte ptr [rip + disp32], 1 (C6 05 disp32 01). It undoes a flag cleared before it.
constexpr ptrdiff_t kCode_SteamStorageOn     = 0x3867EF;
// Right after it: cmp byte ptr [rip + disp32], 0 (80 3D disp32 00) on the same flag; off puts a stand-in for
// Steam's mod list in place (kGlobal_UserServices), which knows the mods folder only.
constexpr ptrdiff_t kCode_WorkshopIfStorage  = 0x370D6A;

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
// Reads all nine slots from disk into those records (rcx = front end). The engine calls it when it builds the
// menu and again on the open menu (after a campaign is deleted). Leaving the menu copies the chosen record
// into the campaign, its list of mods included (0x3DE1E5).
constexpr ptrdiff_t kFnReadSaveSlots          = 0x41AC80;    // [join]
constexpr unsigned char kReadSaveSlots_Starts[] = {0x40, 0x53, 0x55, 0x56, 0x57, 0x41, 0x54};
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

// Rank masks. CONFIRMED live: bit N set means rank N+1.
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

// ---- Actor ------------------------------------------------------
constexpr ptrdiff_t kActor_PosX = 0xA64;             // where the hero stands  [tile_fight]
constexpr ptrdiff_t kActor_PosY = 0xA68;             // [tile_fight]
// Active buffs: vector of 0x418-byte groups {guid, +8 the buff}, as Actor's own save writes them (0x47DE67, 0x4A9D00).
// The guid is left out of any comparison: a load numbers them anew.
constexpr ptrdiff_t kActor_Buffs = 0x460;            // [battle_probe]
constexpr ptrdiff_t kBuff_Stride = 0x418;            // [battle_probe]
constexpr ptrdiff_t kBuff_StatType = 0x08;           // int32  [battle_probe]
constexpr ptrdiff_t kBuff_StatSubType = 0x0C;        // char[0x40]  [battle_probe]
constexpr ptrdiff_t kBuff_Amount = 0x50;             // float  [battle_probe]
constexpr ptrdiff_t kBuff_Duration = 0x54;           // int32  [battle_probe]
// Which kind of stress a stress-over-time buff is: picks the hero's stress modifiers when it ticks (0x60A45D ->
// 0x481557). The engine's save leaves it out, so a loaded one is kind 0.
constexpr ptrdiff_t kBuff_StressKind = 0x154;        // int32  [load_memory]
constexpr int32_t kStat_StressOverTime = 34;         // [load_memory]
// Bleed and blight: vector of 40-byte entries (0x47DED3).
constexpr ptrdiff_t kActor_Dots = 0x10E0;            // [battle_probe]
constexpr ptrdiff_t kDot_Stride = 40;                // [battle_probe]
constexpr ptrdiff_t kDot_EntryId = 0x08;             // int32  [battle_probe]
constexpr ptrdiff_t kDot_Duration = 0x14;            // int32  [battle_probe]
constexpr ptrdiff_t kActor_Stunned = 0x1090;         // [desync]
constexpr ptrdiff_t kActor_BrainCooldowns = 0x1330;  // [brain_cooldowns]

// ---- Area -------------------------------------------------------
constexpr ptrdiff_t kArea_Kind = 0x1C;               // 0 room, 1 corridor  [remote]
constexpr ptrdiff_t kArea_DoorSlots = 0x28;          // 8 x 16 bytes, +0 target 4cc  [remote]
constexpr ptrdiff_t kArea_Knowledge = 0x110;         // the "knowledge" save key  [item_sync]
constexpr ptrdiff_t kArea_PropsBegin = 0x118;        // [prop_ask]
constexpr ptrdiff_t kArea_PropsEnd = 0x120;          // [prop_ask]

// ---- Battle -----------------------------------------------------
constexpr uint32_t kBattle_Surprise = 0x12C;         // [battle_probe]
constexpr ptrdiff_t kBattle_RetreatFails = 0x208;    // [retreat_probe]
constexpr ptrdiff_t kBattle_RetreatStream = 0x2F0;   // [retreat_probe]

// ---- CampSkill --------------------------------------------------
constexpr ptrdiff_t kCampSkill_Id = 0x48;            // [camp_ask]
constexpr ptrdiff_t kCampSkill_Cost = 0x50;          // [camp_ask]
constexpr ptrdiff_t kCampSkill_Uses = 0x54;          // [camp_ask]
constexpr ptrdiff_t kCampSkill_Effects = 0x58;       // [camp_ask]
constexpr ptrdiff_t kCampSkill_EffectsEnd = 0x60;    // [camp_ask]

// ---- CampSkillEffect --------------------------------------------
constexpr ptrdiff_t kCampSkillEffect_For = 0x40;     // [camp_ask]
constexpr size_t kCampSkillEffect_Stride = 0xF8;     // [camp_ask]

// ---- Class ------------------------------------------------------
constexpr ptrdiff_t kClass_IdName = 0x08;            // "swine_drummer_A"  [monster_view]
constexpr ptrdiff_t kClass_Display = 0x89;           // "Swine Drummer"  [monster_view]
constexpr ptrdiff_t kClass_Resists = 0xB10;          // six floats, the base stat array  [monster_view]
constexpr ptrdiff_t kClass_MaxHp = 0xB98;            // 15 / 21 / 8 matched three creatures  [monster_view]

// ---- Dialog -----------------------------------------------------
constexpr size_t kDialog_Buttons = 0x200;            // [hamlet_mirror]

// ---- DialogButton -----------------------------------------------
constexpr size_t kDialogButton_Callable = 0xB8;      // [hamlet_mirror]
constexpr size_t kDialogButton_Size = 0x148;         // [hamlet_mirror]

// ---- Display ----------------------------------------------------
constexpr ptrdiff_t kDisplay_Event = 0x20B8;         // [prop_ask]
constexpr ptrdiff_t kDisplay_Popup = 0x2F10;         // the camp screen takes no click while set  [camp_ask, prop_ask]
constexpr ptrdiff_t kDisplay_HeroPage = 0x3F88;      // [prop_ask]
constexpr ptrdiff_t kDisplay_State = 0x40B0;         // 2 = exploring  [prop_ask, remote, wave_sync]
constexpr ptrdiff_t kDisplay_StateTime = 0x4110;     // [prop_ask]
constexpr ptrdiff_t kDisplay_TeleportDest = 0x46A8;  // [wave_sync]

// ---- Event ------------------------------------------------------
constexpr ptrdiff_t kEvent_Curio = 0x6A0;            // [prop_ask]
constexpr ptrdiff_t kEvent_ItemType = 0x76C;         // [prop_ask]
constexpr ptrdiff_t kEvent_ItemId = 0x770;           // [prop_ask]
constexpr ptrdiff_t kEvent_ItemIndex = 0x774;        // [prop_ask]
constexpr ptrdiff_t kEvent_ByHand = 0x778;           // [prop_ask]
constexpr ptrdiff_t kEvent_Hero = 0xD78;             // [prop_ask]
constexpr ptrdiff_t kEvent_State = 0xD88;            // [prop_ask]

// ---- Hero -------------------------------------------------------
constexpr ptrdiff_t kHero_DrawX = 0x48;              // [movement]
constexpr ptrdiff_t kHero_MaxHp = 0x80;              // [hero_ai]
constexpr ptrdiff_t kHero_PosX = 0xA64;              // a hero figure's walking x  [movement]
constexpr ptrdiff_t kHero_VelX = 0xA7C;              // [movement]
constexpr ptrdiff_t kHero_Force = 0xA88;             // [movement]
constexpr ptrdiff_t kHero_KeepFacing = 0xABC;        // [movement]
constexpr ptrdiff_t kHero_MoveMode = 0xAC0;          // [movement]
constexpr ptrdiff_t kHero_MindTrait = 0x124C;        // [desync]
constexpr ptrdiff_t kHero_Trait = 0x124C;            // [trinket_sync]
constexpr ptrdiff_t kHero_Affliction = 0x1250;       // m_AfflictionTypeId  [desync, resolve_sync, trinket_sync]
constexpr ptrdiff_t kHero_Virtue = 0x1254;           // m_VirtueTypeId  [desync, trinket_sync]
constexpr ptrdiff_t kHero_PendingAffliction = 0x1258; // [desync, resolve_sync, trinket_sync]
constexpr ptrdiff_t kHero_PendingVirtue = 0x125C;    // [desync, trinket_sync]
constexpr ptrdiff_t kHero_Inventory = 0x1280;        // [trinket_sync]
constexpr ptrdiff_t kHero_TrinketsBegin = 0x1288;       // Hero+0x1280 inventory's item vector  [trinket_sync]
constexpr ptrdiff_t kHero_TrinketsEnd = 0x1290;         // [trinket_sync]
constexpr ptrdiff_t kHero_Stress = 0x12FC;           // float, saved as "m_Stress"  [desync, hero_ai, resolve_sync, trinket_sync]
constexpr ptrdiff_t kHero_StressF = 0x12FC;          // [monster_view]
constexpr ptrdiff_t kHero_Id = 0x137C;               // the key the camp counts uses by  [camp_ask]
constexpr ptrdiff_t kHero_Selected = 0x13C8;         // vector<uint32> begin; end at +8  [skill_select]
constexpr ptrdiff_t kHero_ChosenSkill = 0x141C;      // [prop_ask]

// ---- Inv --------------------------------------------------------
constexpr ptrdiff_t kInv_ItemsBegin = 0x08;          // relative to an Inventory::System  [item_sync]
constexpr ptrdiff_t kInv_ItemsEnd = 0x10;            // [item_sync]

// ---- Item -------------------------------------------------------
constexpr ptrdiff_t kItem_Amount = 0x00;             // <= 0 means an empty slot  [trinket_sync]
constexpr ptrdiff_t kItem_Count = 0x00;              // [item_sync]
constexpr ptrdiff_t kItem_Type = 0x04;               // char[64]  [item_sync, trinket_sync]
constexpr ptrdiff_t kItem_TypeHash = 0x44;           // [item_sync, trinket_sync]
constexpr ptrdiff_t kItem_Name = 0x48;               // char[64]  [item_sync, trinket_sync]
constexpr ptrdiff_t kItem_Id = 0x88;                 // hash of the name: the trinket id  [item_sync, trinket_sync]
constexpr ptrdiff_t kItem_Stride = 0x5A8;            // [item_sync, trinket_sync]

// ---- Layout -----------------------------------------------------
constexpr size_t kLayout_EntrySize = 0x40;           // [monster_tooltip]

// ---- Node -------------------------------------------------------
constexpr ptrdiff_t kNode_Left = 0x00;               // [brain_cooldowns]
constexpr ptrdiff_t kNode_Parent = 0x08;             // [brain_cooldowns]
constexpr ptrdiff_t kNode_Right = 0x10;              // [brain_cooldowns]
constexpr ptrdiff_t kNode_IsNil = 0x19;              // [brain_cooldowns]
constexpr ptrdiff_t kNode_Key = 0x1C;                // [brain_cooldowns]
constexpr ptrdiff_t kNode_Value = 0x20;              // [brain_cooldowns]

// ---- Prop -------------------------------------------------------
constexpr ptrdiff_t kProp_Kind = 0x0C;               // [prop_ask, remote]
constexpr ptrdiff_t kProp_Live = 0x10;               // [prop_ask]
constexpr ptrdiff_t kProp_Type = 0xC8;               // [prop_ask]
constexpr ptrdiff_t kProp_X = 0xE0;                  // [prop_ask]
constexpr ptrdiff_t kProp_Clickable = 0x123;         // [prop_ask]
constexpr ptrdiff_t kProp_HasWindow = 0x124;         // [prop_ask]
constexpr ptrdiff_t kProp_Name = 0x125;              // [prop_ask]

// ---- Quest ------------------------------------------------------
constexpr ptrdiff_t kQuest_Type40 = 0x40;            // int  [retreat_probe]
constexpr ptrdiff_t kQuest_Flag104 = 0x104;          // char  [retreat_probe]
constexpr ptrdiff_t kQuest_Def = 0x108;              // [wave_sync]

// ---- QuestDef ---------------------------------------------------
constexpr ptrdiff_t kQuestDef_Type = 0x40;           // [wave_sync]

// ---- Raid -------------------------------------------------------
constexpr ptrdiff_t kRaid_Party = 0x08;              // [camp_probe]
constexpr ptrdiff_t kRaid_PartyBegin = 0x08;         // the party's hero actors  [camp_ask, effect_sync, item_sync, prop_ask, skill_select, tile_fight, trinket_sync]
constexpr ptrdiff_t kRaid_PartyEnd = 0x10;           // [camp_ask, effect_sync, item_sync, prop_ask, skill_select, tile_fight, trinket_sync]
constexpr ptrdiff_t kRaid_Inventory = 0x218;         // the party's Inventory::System  [item_sync]
constexpr ptrdiff_t kRaid_PartyPos = 0x294;          // float; saved as "areatile"  [movement, tile_fight]
constexpr ptrdiff_t kRaid_CurrentHero = 0x438;       // [prop_ask]
constexpr ptrdiff_t kRaid_AreasBegin = 0x740;        // Area* vector, map order  [item_sync]
constexpr ptrdiff_t kRaid_AreasEnd = 0x748;          // [item_sync]
constexpr ptrdiff_t kRaid_4B20 = 0x4B20;             // int  [retreat_probe]
constexpr ptrdiff_t kRaid_Battle = 0x4B20;           // [prop_ask]
constexpr ptrdiff_t kRaid_StreamSelect = 0x4B20;     // [effect_sync]
constexpr ptrdiff_t kRaid_Stream = 0x4B88;           // [effect_sync]
constexpr ptrdiff_t kRaid_Camp = 0x5100;             // [camp_probe]
constexpr ptrdiff_t kRaid_5118 = 0x5118;             // int  [retreat_probe]
constexpr ptrdiff_t kRaid_CampPhase = 0x5118;        // [camp_ask, camp_probe, prop_ask]
constexpr ptrdiff_t kRaid_Respite = 0x511C;          // [camp_ask]
constexpr ptrdiff_t kRaid_CampUses = 0x5120;         // [camp_ask]
constexpr ptrdiff_t kRaid_Loot = 0x5140;             // [camp_probe]
constexpr ptrdiff_t kRaid_Quest = 0x52C0;            // -> quest object  [retreat_probe, wave_sync]
constexpr ptrdiff_t kRaid_Area = 0x55D0;             // [prop_ask, remote]
constexpr ptrdiff_t kRaid_563C = 0x563C;             // char  [retreat_probe]
constexpr ptrdiff_t kRaid_Torch = 0x5F14;            // float; saved as "torchlight"  [movement, tile_fight]
constexpr ptrdiff_t kRaid_Wave = 0x5F38;             // [wave_sync]

// ---- RaidDisplay ------------------------------------------------
constexpr ptrdiff_t kRaidDisplay_State = 0x40B0;     // [tile_fight]
constexpr ptrdiff_t kRaidDisplay_StepTile = 0x40C8;  // the tile the last step recorded  [tile_fight]
// The heroes waiting for their affliction or virtue to be shown: a std::deque<Actor*>, two to a
// block. ProcessQueuedOverstressedActors (0x776E70) takes one, shows it, and makes it current.
constexpr ptrdiff_t kRaidDisplay_BreakBlocks = 0x42B8;   // Actor*** (the block map)  [resolve_sync]
constexpr ptrdiff_t kRaidDisplay_BreakMapSize = 0x42C0;  // blocks in the map, a power of two  [resolve_sync]
constexpr ptrdiff_t kRaidDisplay_BreakFirst = 0x42C8;    // [resolve_sync]
constexpr ptrdiff_t kRaidDisplay_BreakCount = 0x42D0;    // [resolve_sync]
constexpr ptrdiff_t kRaidDisplay_BreakShowing = 0x42D8;  // char: one is being shown  [resolve_sync]

// ---- Skill ------------------------------------------------------
constexpr ptrdiff_t kSkill_Name = 0x08;              // [monster_view]
constexpr ptrdiff_t kSkill_NameOff = 0x08;           // [hero_ai]
constexpr ptrdiff_t kSkill_Category = 0x50;          // [monster_view]
constexpr ptrdiff_t kSkill_CategoryOff = 0x50;       // [hero_ai]
constexpr ptrdiff_t kSkill_TargetsSide = 0x90;       // hero skill: 1 = aims at allies  [hero_ai]
constexpr ptrdiff_t kSkill_Acc = 0x380;              // unconfirmed: read 0.88 live  [monster_view]
constexpr ptrdiff_t kSkill_Crit = 0x384;             // unconfirmed: read 0.12 live  [monster_view]
constexpr ptrdiff_t kSkill_IsMove = 0x3AC;           // non-zero: the engine skips it  [hero_ai]

// ---- Stream -----------------------------------------------------
constexpr ptrdiff_t kStream_State = 0x08;            // [effect_sync, retreat_probe, rng_probe]
constexpr ptrdiff_t kStream_Name = 0x10;             // [rng_probe]

// ---- Tile -------------------------------------------------------
constexpr ptrdiff_t kTile_Type = 0xA0;               // [tile_fight]
constexpr ptrdiff_t kTile_ConditionalPick = 0xA4;    // int32, -1 = no conditional encounter  [tile_fight]
constexpr ptrdiff_t kTile_FightExtra = 0xA8;         // int32, read by the encounter starter  [movement]
constexpr ptrdiff_t kTile_Stride = 200;              // Area+0x00 content records  [tile_fight]

// ---- Vtbl -------------------------------------------------------
constexpr int kVtbl_CombatSkillCount = 0x58 / 8;     // [hero_ai]
constexpr int kVtbl_CombatSkill = 0x60 / 8;          // [hero_ai]

// ---- Wave -------------------------------------------------------
constexpr ptrdiff_t kWave_AreaIndex = 0x38;          // which of +0x20's areas  [wave_sync]
constexpr ptrdiff_t kWave_State = 0x264;             // 2 = between waves, Onward offered  [wave_sync]
constexpr ptrdiff_t kWave_NextAction = 0x268;        // [wave_sync]
constexpr ptrdiff_t kWave_Completed = 0x26C;         // [wave_sync]
constexpr ptrdiff_t kWave_UntilCurio = 0x2FC;        // [wave_sync]
constexpr ptrdiff_t kWave_Transition = 0x374;        // u8, set by Onward  [wave_sync]
constexpr ptrdiff_t kWave_TransitionT = 0x378;       // float, counted down by Update  [wave_sync]
constexpr ptrdiff_t kWave_MashBegin = 0x380;         // the monsters queued for the wave  [wave_sync]
constexpr ptrdiff_t kWave_MashEnd = 0x388;           // [wave_sync]
constexpr ptrdiff_t kWave_TeleportWait = 0x3D0;      // u8  [wave_sync]

// ---- other ------------------------------------------------------

// ---- Functions, vtables and globals (addresses inside Darkest.exe) -------
constexpr ptrdiff_t kAction = 0x50DA40;              // [wave_sync]
constexpr ptrdiff_t kActorGetSkill = 0x5CDEF0;       // [monster_tooltip]
constexpr ptrdiff_t kActorUpdateMovement = 0x47D770; // (Actor*, float dt)  [movement]
constexpr ptrdiff_t kActorAddStress = 0x480FE0;      // float(Actor*, unused, float amount); at 100 it runs the
                                                     // resolve check and queues the hero  [resolve_sync]
constexpr ptrdiff_t kAreaSetKnowledge = 0x5A0400;    // Area::SetKnowledge(Area*, uint const&)  [item_sync]
constexpr ptrdiff_t kAttemptBattleRetreat = 0x7499A0; // [retreat_probe]
constexpr ptrdiff_t kBag = 0x511750;                 // [wave_sync]
constexpr ptrdiff_t kBannerShow = 0x718BA0;          // [guest_ui]
constexpr ptrdiff_t kBattleStep = 0x50CCA0;          // [wave_sync]
constexpr ptrdiff_t kCampaignPartyRetreat = 0x5A92D0; // [retreat_probe]
constexpr ptrdiff_t kCanCamp = 0x771D90;             // [item_sync]
constexpr ptrdiff_t kCanProp = 0x774650;             // [prop_ask]
constexpr ptrdiff_t kCanTrap = 0x7742E0;             // [prop_ask]
constexpr ptrdiff_t kConditionalChooser = 0x5F7250;  // (mash, type index, bool) -> entry or 0  [tile_fight]
constexpr ptrdiff_t kControllerUpdate = 0x427640;    // DungeonController per-frame update  [item_sync]
constexpr ptrdiff_t kCount = 0x50D460;               // [wave_sync]
constexpr ptrdiff_t kCurioEffectApply = 0x4B2CC0;    // CurioInteractionEffectResult::Apply  [effect_sync]
constexpr ptrdiff_t kDebugCampAnywhere = 0x2A6ED34;  // [item_sync]
constexpr uintptr_t kDialogShow = 0x7C7200;          // [hamlet_mirror]
constexpr uintptr_t kDialogSystem = 0x118E5D0;       // [hamlet_mirror]
constexpr ptrdiff_t kDotTick = 0x60A350;             // [effect_sync]
constexpr ptrdiff_t kDotTickGlobal = 0x2AB6AE0;      // its fourth argument at the step call  [effect_sync]
constexpr ptrdiff_t kDungeonViewShow = 0x725870;     // [guest_ui]
constexpr uintptr_t kEmbarkPartyVtable = 0xEBA728;   // [hamlet_mirror]
constexpr ptrdiff_t kFindActorByIndex = 0x60AF80;    // [monster_tooltip]
constexpr ptrdiff_t kFindCampingSkill = 0x5D3B80;    // [camp_ask]
constexpr ptrdiff_t kFindEffect = 0x4F3E50;          // Effect* (?, const char* name)  [effect_sync]
constexpr ptrdiff_t kFnInteractWithProp = 0x7747C0;  // [remote]
constexpr ptrdiff_t kFnInteractableProp = 0x76E160;  // [remote]
constexpr ptrdiff_t kFnItemSlotRender = 0x7E8050;    // [remote]
constexpr ptrdiff_t kFnLeaveDungeon = 0x74CE00;      // [remote]
constexpr ptrdiff_t kFnShowCurio = 0x7107C0;         // [remote]
constexpr ptrdiff_t kFnTravelGate = 0x42C290;        // [remote]
constexpr ptrdiff_t kFnTravelSlot = 0x42C3F0;        // [remote]
constexpr ptrdiff_t kGlobal_BlockingQuest = 0x2A71238; // [retreat_probe]
constexpr ptrdiff_t kGlobal_HandleMgr = 0x118DFD8;   // [movement]
constexpr ptrdiff_t kGlobal_PlotQuests = 0x118E0B0;  // [guest_ui]
constexpr ptrdiff_t kGlobal_RaidDisplay = 0x118E570; // [camp_probe, item_sync, wave_sync]
constexpr ptrdiff_t kGlobal_RaidForQuest = 0x118E2C8; // [guest_ui]
constexpr ptrdiff_t kGlobal_TrinketTypeHash = 0x2A6F868; // [trinket_sync]
constexpr ptrdiff_t kGlobal_WaveQuestType = 0x2628598; // [wave_sync]
constexpr ptrdiff_t kHandleRelease = 0x382860;       // what the engine does with the copy's +0xB0  [movement]
constexpr ptrdiff_t kHandleStepOnNewTile = 0x774CC0; // RaidDisplay::HandleStepOnNewTile  [tile_fight]
constexpr ptrdiff_t kHandleTileContents = 0x772F20;  // RaidDisplay::HandleTileContents  [tile_fight]
constexpr ptrdiff_t kHash_Individual = 0x2A6CC24;    // the hash of "individual"  [camp_ask]
constexpr ptrdiff_t kHeroDeselectSkill = 0x5CDF70;   // [prop_ask]
constexpr uintptr_t kHeroDragRender = 0x7CF060;      // [drag_watch]
constexpr ptrdiff_t kHeroPanelShow = 0x734330;       // [guest_ui]
constexpr ptrdiff_t kHeroSkillGrid = 0x7B8350;       // [monster_tooltip]
constexpr ptrdiff_t kHeroUseItem = 0x429750;         // DungeonController::HeroUseItem  [item_sync]
constexpr ptrdiff_t kHero_ToggleSkill = 0x5D4F70;    // [skill_select]
constexpr ptrdiff_t kHiddenDoor = 0x7745E0;          // RaidDisplay::InteractWithHiddenDoor  [prop_ask]
constexpr ptrdiff_t kInteractProp = 0x7747C0;        // [prop_ask]
constexpr ptrdiff_t kInteractTrap = 0x774410;        // [prop_ask]
constexpr ptrdiff_t kInvSetSlot = 0x5DF8F0;          // [item_sync]
constexpr ptrdiff_t kInventoryAdd = 0x5DFB00;        // [item_sync]
constexpr ptrdiff_t kInventorySettle = 0x5E1830;     // recount + merge + notify  [item_sync, trinket_sync]
constexpr ptrdiff_t kInventoryShow = 0x735DB0;       // [guest_ui]
constexpr ptrdiff_t kInvestigate = 0x7111E0;         // [prop_ask]
constexpr ptrdiff_t kItemClear = 0x5DE910;           // Item::Clear(item)  [item_sync, trinket_sync]
constexpr ptrdiff_t kItemConstruct = 0x5DD530;       // [item_sync]
constexpr ptrdiff_t kItemCopy = 0x3CDF60;            // [item_sync]
constexpr ptrdiff_t kItemDestroy = 0x3CE100;         // [item_sync]
constexpr ptrdiff_t kItemOnCurio = 0x712E40;         // [prop_ask]
constexpr ptrdiff_t kLayoutIndex = 0x11852F4;        // [monster_tooltip]
constexpr ptrdiff_t kLayoutStack = 0x11854CC;        // [monster_tooltip]
constexpr ptrdiff_t kLootClose = 0x717620;           // [guest_ui]
constexpr ptrdiff_t kLootShowScreen = 0x715610;      // [guest_ui]
constexpr ptrdiff_t kMapIntIntIndex = 0x384B40;      // [brain_cooldowns]
constexpr ptrdiff_t kMapShow = 0x73D9C0;             // [guest_ui]
constexpr ptrdiff_t kModifyTorch = 0x6155F0;         // [movement]
constexpr ptrdiff_t kMonsterPanelDraw = 0x705990;    // [monster_tooltip]
constexpr ptrdiff_t kMove = 0x50D310;                // [wave_sync]
constexpr ptrdiff_t kMoverSeek = 0x35F420;           // (float* mover, float* target, float* lead_vel, float stop)  [movement]
constexpr ptrdiff_t kOnward = 0x6F2640;              // [wave_sync]
constexpr ptrdiff_t kOpenCurio = 0x712B70;           // [prop_ask]
constexpr ptrdiff_t kOverlayCampIntro = 0x707FF0;    // [camp_probe]
constexpr ptrdiff_t kOverlayCampSkills = 0x70A1E0;   // [camp_probe]
constexpr ptrdiff_t kPanelUseItem = 0x738480;        // the item grid's click: HeroUseItem(selected hero)  [item_sync]
constexpr ptrdiff_t kPerformCampingSkill = 0x5C7420; // [camp_probe]
constexpr ptrdiff_t kPick = 0x50C2A0;                // [wave_sync]
constexpr ptrdiff_t kProcessEffects = 0x60BD40;      // Raid::ProcessEffectQueue  [effect_sync]
constexpr uintptr_t kProgressForward = 0x6E2150;     // [hamlet_mirror]
constexpr uintptr_t kProvisionVtable = 0xEBDDE8;     // [hamlet_mirror]
constexpr ptrdiff_t kQuestContinue = 0x7504E0;       // [guest_ui]
constexpr ptrdiff_t kQuestReturnHome = 0x7506C0;     // the same screen's "return to the Hamlet"  [guest_ui]
constexpr ptrdiff_t kQuestPresentation = 0x74E880;   // [guest_ui]
constexpr uintptr_t kQuestSelectVtable = 0xEBE530;   // [hamlet_mirror]
constexpr ptrdiff_t kQueueEffect = 0x60B400;         // Raid::QueueEffect  [effect_sync]
constexpr ptrdiff_t kRaidDisplayGlobalRva = 0x118E570; // [remote]
constexpr ptrdiff_t kRaidDisplayUpdate = 0x75A530;   // RaidDisplay::Update(this, float dt)  [tile_fight]
constexpr ptrdiff_t kRaidGlobalRva = 0x118E2C8;      // [remote]
constexpr ptrdiff_t kRngDraw = 0x28FCD0;             // int draw(RngStream*), as the curio uses it  [effect_sync]
constexpr ptrdiff_t kRngStream = 0x2ADD250;          // the stream the curio draws its seed from  [effect_sync]
constexpr uintptr_t kRulesStreamRva = 0x2ADD250;     // [rng_probe]
constexpr int32_t kSkillId_Move = 16545747;          // every hero's Move (hash of its name)
constexpr ptrdiff_t kRva_AutoSelect = 0x5AAE30;      // [hero_ai]
constexpr ptrdiff_t kRva_FreeVector = 0x233DE0;      // [hero_ai]
constexpr ptrdiff_t kRva_SkillUsable = 0x5AE3F0;     // [hero_ai]
constexpr ptrdiff_t kRva_ValidTargets = 0x5AA8C0;    // [hero_ai]
constexpr ptrdiff_t kSaveGame = 0x60D610;            // FUN_1405FEB80, persist.*.json  [camp_probe, resync]
constexpr ptrdiff_t kSelectedHero = 0x42AD80;        // the hero the raid UI has selected  [item_sync]
constexpr ptrdiff_t kShowRetreatButton = 0x74B430;   // [retreat_probe]
constexpr ptrdiff_t kShowSelectedHero = 0x7344C0;    // [guest_ui]
constexpr ptrdiff_t kStartCamp = 0x771F20;           // FUN_140763070(RaidDisplay*)  [camp_probe]
constexpr ptrdiff_t kStartTeleport = 0x76FDA0;       // [wave_sync]
constexpr ptrdiff_t kSwapTrinket = 0x5D3590;         // Hero::SwapTrinket(hero, old_id, new_id)  [trinket_sync]
constexpr ptrdiff_t kTileAssign = 0x5A1DA0;          // Tile& Tile::operator=(const Tile&)  [movement]
constexpr ptrdiff_t kTileCopy = 0x42C6B0;            // Tile::Tile(const Tile&) into zeroed storage  [movement]
constexpr ptrdiff_t kTorchDrainPerStep = 0x6159A0;   // Raid per-step torch drain  [tile_fight]
constexpr uintptr_t kTownDisplayVtable = 0xEC37A8;   // [hamlet_mirror]
constexpr uintptr_t kTownOpenBuilding = 0x6D8FC0;    // [hamlet_mirror]
constexpr ptrdiff_t kTrapDisarmed = 0x714B80;        // [effect_sync]
constexpr ptrdiff_t kTrapTriggered = 0x70ECC0;       // [effect_sync]
constexpr ptrdiff_t kUpdateTrinketBuffs = 0x481A40;  // Actor::UpdateTrinketBuffs  [trinket_sync]
constexpr ptrdiff_t kVectorDestroy = 0x243C40;       // [item_sync]
constexpr ptrdiff_t kVtCurioLeave = 0xEC8508;        // the curio window's X, a closure holding the event  [prop_ask, remote]
constexpr ptrdiff_t kVtHungerButton1 = 0xEC8890;     // [remote]
constexpr ptrdiff_t kVtHungerButton2 = 0xEC8498;     // [remote]
constexpr ptrdiff_t kVtObstacleUseItem = 0xEC8460;   // [remote]
constexpr ptrdiff_t kWaveUpdate = 0x50CA10;          // WaveLogic::Update(this, float dt)  [wave_sync]

// ---- Named from bare numbers in the code -------------------------
constexpr ptrdiff_t kActor_Name = 0x8;               // char[], inline  [controller]
constexpr ptrdiff_t kActor_WalkTarget = 0xA7C;       // [movement]
constexpr ptrdiff_t kActor_WalkSpeed = 0xAB4;        // float  [movement]
constexpr ptrdiff_t kActor_ControlA = 0x1098;        // [player_monster]
constexpr ptrdiff_t kActor_ControlB = 0x109C;        // [player_monster]
constexpr ptrdiff_t kActor_Field1306 = 0x1306;       // meaning not known; the resolve check and the monster-turn test read it  [player_monster]
constexpr ptrdiff_t kActor_Field1310 = 0x1310;       // meaning not known; the monster-turn test reads it  [player_monster]
constexpr ptrdiff_t kArea_Field2C = 0x2C;            // area[5], high half; meaning not known  [movement]
constexpr ptrdiff_t kArea_Field30 = 0x30;            // area[6], low half; meaning not known  [movement]
constexpr ptrdiff_t kArea_Field34 = 0x34;            // meaning not known  [movement]
constexpr ptrdiff_t kArea_ContentCount = 0xA8;       // [movement]
constexpr ptrdiff_t kArea_State = 0x110;             // [item_sync]
constexpr ptrdiff_t kArea_Reversed = 0x188;          // bool  [movement]
constexpr ptrdiff_t kBuildingWidget_Desc = 0xA4;     // [hamlet_mirror]
constexpr ptrdiff_t kBuildingWidget_Id = 0xE4;       // [hamlet_mirror]
constexpr ptrdiff_t kCampEntry_Used = 0x10;          // bool  [item_sync]
constexpr ptrdiff_t kCampScreen_Choosing = 0x8;      // cleared when the player has chosen  [camp_probe]
constexpr ptrdiff_t kCampScreen_Leaving = 0x24;      // [camp_probe]
constexpr ptrdiff_t kController_Inventory = 0x320;   // [item_sync]
constexpr ptrdiff_t kDisplay_AltMode = 0x36DC;       // read by the camp check  [item_sync]
constexpr ptrdiff_t kDropTarget_Hero = 0x28;         // [hamlet_mirror]
constexpr ptrdiff_t kEmbarkA = 0x6DFB40;             // [hamlet_mirror]
constexpr ptrdiff_t kEmbarkB = 0x6E7C70;             // [hamlet_mirror]
constexpr ptrdiff_t kEmbarkParty_SlotsBegin = 0x88;  // [hamlet_mirror]
constexpr ptrdiff_t kEmbarkParty_SlotsEnd = 0x90;    // [hamlet_mirror]
constexpr ptrdiff_t kEmbarkSlot_Drop = 0x158;        // [hamlet_mirror]
constexpr ptrdiff_t kFuncVt_Call = 0x10;             // std::function vtable: _Do_call  [prop_ask]
constexpr ptrdiff_t kGameMenu_Destroy = 0x80DF20;    // [hamlet_mirror]
constexpr ptrdiff_t kGameMenu_Show = 0x80E340;       // [hamlet_mirror]
constexpr ptrdiff_t kGameMenu_Hide = 0x80E5A0;       // [hamlet_mirror]
constexpr ptrdiff_t kGlobal_Tweens = 0x2625100; // [hamlet_mirror]
constexpr ptrdiff_t kGlobal_AmbushChance = 0x2ADD5EC; // float, rules.json ambush_camping_base_chance  [camp_probe]
constexpr ptrdiff_t kGlobal_NoTarget = 0x2C3A080;    // two floats  [movement]
constexpr ptrdiff_t kGlobal_NoTarget3 = 0x2C3A088;   // the third float  [movement]
constexpr ptrdiff_t kHeroPanel_Tab = 0xC8;           // which page of the panel is open  [guest_ui]
constexpr ptrdiff_t kLootScreen_Take = 0x218;        // bool  [guest_ui]
constexpr ptrdiff_t kLootScreen_Close = 0x219;       // bool  [guest_ui]
constexpr ptrdiff_t kNode_Key2 = 0x20;               // the second half of a two-part key  [camp_ask]
constexpr ptrdiff_t kNode_ValueAfterKey2 = 0x28;     // [camp_ask]
constexpr ptrdiff_t kPanel_State = 0x58;             // [hamlet_mirror]
constexpr ptrdiff_t kPlotDb_Begin = 0x48;            // [guest_ui]
constexpr ptrdiff_t kPlotDb_End = 0x50;              // [guest_ui]
constexpr ptrdiff_t kPlotQuest_Id = 0x40;            // [guest_ui]
constexpr ptrdiff_t kPlotQuest_CanRetreat = 0x584;   // bool  [guest_ui]
constexpr ptrdiff_t kPropType_HasWindow = 0x649;     // bool  [prop_ask]
constexpr ptrdiff_t kQuest_PlotId = 0x40;            // [guest_ui]
constexpr ptrdiff_t kQuest_IsPlot = 0x104;           // bool  [guest_ui]
constexpr ptrdiff_t kQuest_CampEntriesBegin = 0x2F0; // [item_sync]
constexpr ptrdiff_t kQuest_CampEntriesEnd = 0x2F8;   // [item_sync]
constexpr ptrdiff_t kQuestInfo_State = 0x148;        // [guest_ui]
constexpr ptrdiff_t kQuestInfo_Fade = 0x150;         // 1 = fading  [guest_ui]
constexpr ptrdiff_t kQuestInfo_Alpha = 0x15C;        // float  [guest_ui]
constexpr ptrdiff_t kRaid_InventoryBegin = 0x220;    // [movement]
constexpr ptrdiff_t kRaid_InventoryEnd = 0x228;      // [movement]
constexpr ptrdiff_t kRaid_WalkFlag = 0x440;          // meaning not known: compared between the games only  [movement]
constexpr ptrdiff_t kRaid_RoomId = 0x758;            // [item_sync]
constexpr ptrdiff_t kSaveSlot_Occupied = 0x145;      // bool  [join]
constexpr ptrdiff_t kServices_InstalledMods = 0x20;          // vector  [join]
constexpr ptrdiff_t kServices_PendingMods = 0x80;          // vector  [join]
// The mods a campaign loads with. Darkest holds the save's list; the mounter (0x3F1170) looks each one up
// in the installed list by id and source (0x38F0B0) and skips, without a word, any it does not find.
constexpr ptrdiff_t kDarkest_CampaignMods = 0x950;   // vector of kCampaignMod_Size  [mod_check]
constexpr size_t    kCampaignMod_Size = 0xC0;        // id char[0x80], source char[0x40]  [mod_check]
constexpr ptrdiff_t kInstalledMod_Files = 0x08;      // vector: the mod's modfiles.txt  [mod_check]
constexpr size_t    kInstalledMod_FileSize = 0x204;  // [mod_check]
constexpr ptrdiff_t kInstalledMod_Dir = 0x20;        // char[], where its files are  [mod_check]
constexpr ptrdiff_t kInstalledMod_Id = 0x620;        // char[0x80]  [mod_check]
constexpr ptrdiff_t kInstalledMod_Source = 0x6A0;    // char[0x40]  [mod_check]
constexpr ptrdiff_t kStorage_QueueA = 0x110;         // commands waiting  [hamlet_mirror]
constexpr ptrdiff_t kStorage_QueueB = 0x150;         // [hamlet_mirror]
constexpr ptrdiff_t kStorage_WriteFile = 0x2487E0;   // [hamlet_mirror]
constexpr ptrdiff_t kStorage_WritePath = 0x248AA0;   // [hamlet_mirror]
constexpr ptrdiff_t kTile_RoomId = 0x18;             // the room a corridor end leads to  [movement]
constexpr ptrdiff_t kTile_MapPos = 0x3C;             // [movement]
constexpr ptrdiff_t kTile_CurioId = 0x50;            // [movement]
constexpr ptrdiff_t kTile_MashIndex = 0x54;          // [tile_fight]
constexpr ptrdiff_t kTile_MashType = 0x58;           // [tile_fight]
constexpr ptrdiff_t kTile_Handle = 0xB0;             // [movement]
constexpr ptrdiff_t kTile_Handle2 = 0xB4;            // [movement]
constexpr ptrdiff_t kTown_QuestSelect = 0x3478;      // [hamlet_mirror]
constexpr ptrdiff_t kTown_EmbarkParty = 0x3640;      // [hamlet_mirror]
constexpr ptrdiff_t kTown_Provision = 0x3770;        // [hamlet_mirror]
constexpr ptrdiff_t kTown_BuildingsBegin = 0x5548;   // [hamlet_mirror]
constexpr ptrdiff_t kTown_BuildingsEnd = 0x5550;     // [hamlet_mirror]
constexpr ptrdiff_t kTown_Busy = 0x58A8;             // [hamlet_mirror]
constexpr ptrdiff_t kTown_BuildingId = 0x6050;       // [hamlet_mirror]
constexpr ptrdiff_t kTown_BuildingOpen = 0x6064;     // bool  [hamlet_mirror]
constexpr ptrdiff_t kTown_EnterMatch = 0x6D9E40;     // [hamlet_mirror]
constexpr ptrdiff_t kTown_GoOffline = 0x6DFE00;      // [hamlet_mirror]
constexpr ptrdiff_t kTown_Update = 0x6E58E0;         // [hamlet_mirror]
constexpr ptrdiff_t kDialogSystem_Count = 0x20;            // [hamlet_mirror]
constexpr ptrdiff_t kWave_ListBegin = 0x20;          // [wave_sync]
constexpr ptrdiff_t kWave_ListEnd = 0x28;            // [wave_sync]
constexpr ptrdiff_t kHolder_Begin = 0x08;            // a list object: its vector  [battle_probe]
constexpr ptrdiff_t kHolder_End = 0x10;

} // namespace off

} // namespace ddc
