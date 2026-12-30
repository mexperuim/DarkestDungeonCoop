#pragma once
#include <cstddef>
#include <cstdint>

namespace ddc {

// The co-op transport.
//
// Deliberately our OWN socket rather than the game's ENet/GameCommandsManager
// bus. That bus works and would carry bytes, but it routes into engine code that
// assumes a live PlayFab/arena session -- the same assumption that crashed the
// game when the multiplayer flag was set standalone. A plain socket of our own
// cannot touch the engine's netcode and cannot cause a suspicious-match report.
//
// TCP. This was UDP first, which was wrong: the game is turn-based and the gate
// already waits ~1s per turn, so latency is not a constraint, while a single
// lost action costs a gate timeout and a permanently diverged battle. UDP also
// has no notion of "connected", so a timeout was the only way to notice a dead
// peer -- and a turn-gate timeout is the most damaging failure this mod has.
// MenaceCoop, which works, used TCP.

enum class Role : uint8_t { None = 0, Host = 1, Guest = 2 };

enum class MsgType : uint8_t {
    Hello = 1,       // who I am
    BattleSeed = 2,  // host -> guest: adopt this seed for the Battle RNG stream
    Action = 3,      // an actor's decision: guid + skill id + targets
    StateSnapshot = 4,  // host -> guest: every actor's rank and HP after a decision
    GameState = 5,      // host -> guest: where the host is (front end, town, raid)
    BattleStart = 6,    // host -> guest: the encounter, by monster identifier
    ModList = 7,        // host -> guest: the mods this campaign requires
    Resync = 8,         // host -> guest: my save has been copied to you, adopt it
    AreaMove = 9,       // host -> guest: I walked into this room
    RankMove = 10,      // either way: this actor shifted this many ranks
    GuidMap = 11,       // host -> guest: my guid for each actor-array slot
    PartyPos = 12,      // host -> guest: where along the current area the party stands
    TileFight = 13,     // host -> guest: I stepped on this fight tile
    TrinketState = 14,  // host -> guest: each hero's equipped trinket ids
    ItemUse = 15,       // host -> guest: I used this item on this hero
    PartyState = 16,    // host -> guest: each hero's HP and stress
    SaveBegin = 17,     // host -> guest: a campaign is coming, N files
    SaveChunk = 18,     // host -> guest: a piece of one save file
    SaveEnd = 19,       // host -> guest: that was all of it
    ResyncRequest = 20, // guest -> host: FIX DESYNC was pressed
    BattleSurprise = 21, // host -> guest: who is surprised in the fight just created
    DlcMissing = 22,     // guest -> host: I cannot load your campaign, and why
    PartyRetreat = 23,   // host -> guest: the party is running from this fight
    CampState = 24,      // host -> guest: the campfire opened or closed
    CampSkill = 60,      // host -> guest: a camping skill was used
    HallwayMove = 61,    // host -> guest: a hero changed rank outside a fight
    AreaKnowledge = 62,  // host -> guest: how much of each area the party knows
    PartySupplies = 63,  // host -> guest: the party inventory's totals
    EffectApply = 64,    // host -> guest: a curio/trap gave this hero this effect
    EffectProcess = 65,  // host -> guest: apply the effects sent so far, with this roll
    DotTick = 66,        // host -> guest: a step ticked this hero's DOTs, with this roll
    Seats = 67,          // host -> guests: teams, and who commands each unit
    SeatRequest = 68,    // both ways: release a unit (seats.cpp)
    RoundRng = 69,       // host -> guests: the dice a round's initiative is rolled from
    PlayerAssign = 70,   // host -> one guest, after Hello: you are player N
    Ping = 71,           // both ways, to the next machine: answer with a Pong
    Pong = 72,           // the Ping's own stamp, sent straight back
    Cursor = 73,         // any player -> everyone (relayed): where my mouse is in the Hamlet
    PlayerName = 74,     // guest -> host: the display name this player chose
    PlayerNames = 75,    // host -> guests: every player's display name
    HamletInput = 76,    // host -> guests: one of the host's inputs in the Hamlet
    HamletSave = 77,     // host -> guests: the host's game saved an estate file in the Hamlet
    HamletScreen = 78,   // both ways: which Hamlet screen this game shows (hamlet_mirror.cpp)
    WaveStep = 79,       // host -> guests: a Farmstead wave roll, with its dice (wave_sync.cpp)
    RetreatFailed = 80,  // host -> guests: the host's retreat roll failed on this hero's turn
    ResolveRng = 81,     // host -> guests: the dice a hero's resolve check is rolled from
    PartyLayout = 82,    // host -> guests: which party-inventory slot holds what (item_sync.cpp)
    TurnDice = 83,       // host -> guests: the dice a turn's start rolls from (turn_dice_sync.cpp)
    ItemRefused = 84,    // host -> one guest: its out-of-fight item use was not done, and why
    SkillSelect = 85,    // host -> guests: a hero's equipped combat skills changed (skill_select.cpp)
    CampAsk = 87,        // guest -> host: use my hero's camping skill (camp_ask.cpp)
    CampAnswer = 88,     // host -> that guest: done, or why not
    PropAsk = 89,        // guest -> host: disarm this trap / use this curio with my hero (prop_ask.cpp)
    PropAnswer = 90,     // host -> that guest: done, or why not
    PropDone = 91,       // host -> guests: a trap or curio is used up
    SharedLog = 86,      // each game -> the others: a piece of its masked log (shared_log.cpp)
};

// The encounter the host has just entered, named the way the engine names it.
//
// Actor+0x08 is the DISPLAY name ("Bone Rabble"); the engine's own identifier
// comes from the actor's definition and looks like "skeleton_common_A". Only the
// identifier can describe a fight to the other machine, because it is what the
// Darkest singleton's first-room record accepts.
//
// Four, because that is how many name slots the engine has.
constexpr int kMaxEncounterMonsters = 4;
constexpr int kEncounterNameLen = 32;

struct BattleStartMsg {
    uint32_t seq;                                   // the decision clock at entry
    uint8_t  count;
    uint8_t  reserved[3];
    char     names[kMaxEncounterMonsters][kEncounterNameLen];
};

// Where the host is, so the guest can follow it.
//
// The guest plays no campaign -- no estate, no roster, no quest -- so it cannot
// arrive anywhere by playing and has to be told. Darkest::UpdateStateInternal is
// one switch over a single global (see kGlobal_GameState), and the values were
// read live: 2 front end, 6/7/8 raid, 18 town, 19 the Hamlet.
//
// Reported, not obeyed. The guest displays this; it does not put itself into the
// host's state. Mirroring 19 would only show it an empty Hamlet, and the one
// case where the guest should actually MOVE -- the host entering a battle -- is
// worth building separately and deliberately rather than falling out of a
// number changing.
// WHAT THIS MACHINE IS DOING ABOUT THE CURRENT TURN (v41). A stuck or parted fight
// is PROVEN from these reports, never guessed from how long a turn has taken --
// in a strategy game a player may think for minutes.
//   kTurnBusy     animating, loading, an AI-played unit, or a decision already in
//                 hand: this will change by itself
//   kTurnDeciding this player is choosing for its own unit: changes when they do
//   kTurnWaiting  waiting for another player's decision with none in hand: changes
//                 only when a message arrives
constexpr uint8_t kTurnBusy = 0;
constexpr uint8_t kTurnDeciding = 1;
constexpr uint8_t kTurnWaiting = 2;

struct GameStateMsg {
    int32_t  state;        // the raw value; names live in game_state.cpp
    uint8_t  in_battle;    // the mod sees a live battle right now
    uint8_t  turn;         // kTurnBusy / kTurnDeciding / kTurnWaiting
    // A guest: its game is following the host's campaign, so wherever the host
    // is, it is on its way there. One that has left to its own main menu is
    // connected but not coming, and nothing waits for it. Always 1 on the host.
    uint8_t  following;
    // The host: its game is standing still for a player who is loading in (the
    // sync barrier). Every guest holds its own game for as long as this says so --
    // input, its test AI, and any turn about to be chosen. Always 0 from a guest.
    uint8_t  held;
    // The shared action clock (see DecisionClock): now, and when this side's
    // current battle began. A guest that loads a fight numbers its actions from
    // these, or every snapshot after it is compared against the wrong turn.
    uint32_t decision_clock;
    uint32_t battle_start_clock;
    // Whose turn this side's battle is on (guid), 0 when nobody is deciding. Two
    // battles on the same action count but different actors have parted.
    uint32_t acting_guid;
    // Messages this machine has sent to / received from the one this report goes
    // to, on this connection, not counting these reports. When both ends' numbers
    // agree nothing is on its way either way, and a report that says "waiting"
    // is the whole truth rather than a moment of it.
    uint32_t sent;
    uint32_t received;
    // A guest: a fight is on its way into this game -- a fight tile from the host
    // waiting to be replayed here, the area move in front of it, or this game's
    // own battle being built (states 1-4). With it clear, a guest standing in the
    // dungeon outside the host's fight, with nothing in flight either way, will
    // never enter that fight by itself (protocol 43). Always 0 from the host.
    uint8_t  arriving;
    uint8_t  reserved[3];
};

// One actor's observable state. HP travels as raw float BITS so it can be
// compared exactly -- in lockstep both machines run identical arithmetic on
// identical inputs, and a tolerance would hide the small early divergence that
// grows into a visibly different battle.
constexpr int kMaxSnapshotActors = 16;

// Which execution path a decision takes. The engine dispatches on the skill's
// type string (Skill+0x50) into four different methods, and they do NOT take the
// same arguments -- so a single "skill + target" shape cannot describe all of
// them. Carrying the kind means the receiving side knows which seam to apply it
// through instead of inferring it.
enum class ActionKind : uint8_t {
    Attack   = 1,   // Battle::Actor_DoAttackSkill
    Friendly = 2,   // Battle::Actor_DoSkillFriendly   -- heals, buffs, guard
    Teleport = 3,   // Battle::Actor_DoTeleportSkill   -- Gatekeeper and cell_white only
    Move     = 4,   // Battle::Actor_MoveSkill         -- skill_id unused, move_ranks used
};

// A full-party AoE heal was observed hitting all four heroes. Eight is headroom,
// not a measured bound.
constexpr int kMaxTargets = 8;
constexpr int kMaxCooldowns = 8;   // monster-brain cooldown entries carried per decision

#pragma pack(push, 1)
struct MsgHeader {
    uint8_t type;
    uint8_t version;
    uint16_t length;   // payload bytes following this header
};

struct ActionMsg {
    uint8_t  kind;           // ActionKind
    uint8_t  target_count;   // entries of `targets` actually present on the wire
    int8_t   move_ranks;     // Move only: signed rank shift
    uint8_t  reserved;

    uint32_t actor_guid;     // Actor vtable slot 5 -- verified identical across processes

    // The skill's own id (Skill+0x4C), NOT an index into a skill array.
    //
    // An index cannot work for heroes: locating a hero's skill array needs the
    // actor -> definition -> class walk, and that walk does not work for them --
    // every hero decision logged index=-1. An id needs no array at all, because
    // the engine resolves one itself:
    //     skill = actor->vtbl[0x60/8](actor, 1, id, 0)
    // Ids also proved stable across processes and runs (Junia 737923842,
    // Reynauld 970492906) with different pointers each time, which is the
    // property a wire value has to have. They are hashes, hence int32.
    int32_t  skill_id;

    // The 0-based rank the SENDER used locally, for the monster target seam,
    // which rewrites a rank into the selector's returned vector<int> and is
    // already proven working. Kept alongside the guids rather than derived from
    // them: guid -> rank means picking a bit out of rank_mask, and a size-2
    // monster occupies two ranks at once, so that conversion is a guess this
    // does not need to make. 0xFF = no target.
    //
    // Which decision of the battle this is, counted from 1.
    //
    // Both machines execute the SAME sequence of decisions, so this index means
    // the same thing on both. Without it nothing tied an action to a turn, and a
    // stale one could be applied to the wrong one: a live run replayed decision
    // #1's action -- skill AND rng state -- on turn 7, so the host cast an AoE
    // the guest had cast six turns earlier while the guest cast something else.
    //
    // Over UDP, reordering and duplication are ordinary, not exceptional. An
    // action older than the turn being waited on is dropped; a newer one is left
    // pending until its turn arrives.
    uint32_t seq;

    // The sender's Battle RNG state at the moment it made this decision.
    //
    // CONTINUOUS CORRECTION, rather than trying to make both sides consume the
    // same number of draws. A shared seed only guarantees the same SEQUENCE, and
    // the two machines do genuinely different work: the guest runs an AI where
    // the host has a player clicking. Measured live -- identical state entering
    // the first monster turn, diverged by the first hero turn.
    //
    // Chasing consumers one at a time failed twice. Shipping the authoritative
    // state with every decision fixes the whole class instead: whatever either
    // side drew, the receiver realigns before executing.
    int32_t rng_state;

    // The sender's RULES stream state at the same moment. The resolve check
    // (affliction or virtue at 100 stress) and its trait roll draw from the Rules
    // stream, not Battle -- which nothing kept in step, because it is seeded once
    // at launch and drawn by menus and loading screens ever since. One fight split
    // on exactly this: host rolled Selfish, guest rolled a virtue, the virtue's
    // extra Battle draw shifted the stream, and the next round's initiative came
    // out in a different order on each machine.
    int32_t rules_state;

    // The acting unit's MONSTER-BRAIN COOLDOWNS (Actor+0x1330, skill id -> rounds
    // left) after its brain chose this turn. Only the game that commands a monster
    // runs its brain; everywhere else the turn arrives here and the brain is
    // bypassed, so the countdown never moved there. The Foreman's "bonus turn when
    // Hasten Sowing is ready" (bonus_initiative_desires) then fired only on the
    // commanding game -- an extra turn on one machine, the 12-07 Farmstead desync.
    // The receiver writes these with the engine's own map insert (as its save
    // loader does) before it plays the same turn.
    uint8_t  cd_count;
    uint8_t  cd_pad[3];
    int32_t  cd_keys[kMaxCooldowns];
    int32_t  cd_vals[kMaxCooldowns];

    // MUST come before `targets`. It used to sit after, and because the wire
    // encoding truncates the unused tail of `targets`, a message with no guid
    // targets cut this field off entirely -- every rank arrived as 0. The host
    // then overrode its own correct targets (1, 1, 2, 3) with 0 and attacked the
    // front hero every time, labelling it "(from the guest)". Nothing failed:
    // 5 sent, 5 received, 4 applied, no parse errors. Only the targeting was
    // silently wrong. Every fixed field goes ahead of the variable-length tail.
    uint8_t  target_rank;

    // Targets as GUIDs, the canonical cross-machine identity. VARIABLE LENGTH:
    // only the first `target_count` entries are transmitted, so this must stay
    // the LAST member.
    uint32_t targets[kMaxTargets];
};
#pragma pack(pop)

// Wire size of an ActionMsg carrying `count` targets. Only the targets actually
// present are sent; the header's length field carries the rest.
constexpr uint16_t ActionMsgBytes(int count) {
    const size_t unused = static_cast<size_t>(kMaxTargets - count) * sizeof(uint32_t);
    return static_cast<uint16_t>(sizeof(ActionMsg) - unused);
}

// The truncation boundary must fall exactly at `targets`, which is only true
// while every fixed field precedes it. Moving a scalar below the array silently
// drops it from short messages -- so let the compiler refuse instead.
static_assert(offsetof(ActionMsg, targets) == ActionMsgBytes(0),
              "every fixed ActionMsg field must precede the variable-length targets array");

// v2: skill_index (uint8) -> skill_id (int32), multiple guid targets, and a
// kind, because Actor_MoveSkill(Actor*, int) cannot be expressed as skill +
// target at all.
#pragma pack(push, 1)
struct SnapshotActor {
    uint32_t guid;
    uint16_t rank_mask;
    uint8_t  is_hero;
    uint8_t  pad;
    uint32_t hp_bits;
    // STRESS, for the same reason as HP and with more at stake. Stress is dealt
    // throughout a fight and was synced only between fights, so the two sides
    // drifted apart inside one -- and at 100 a hero becomes afflicted or
    // virtuous, which changes their stats and how they act. Keeping the number
    // identical keeps that moment identical on both screens.
    uint32_t stress_bits;
    // STUNNED (Actor+0x1020, a float, found by its save key). A stun that
    // differs makes one machine skip a turn the other plays: the rounds end on
    // different actors and both wait on each other for ever.
    uint32_t stun_bits;
    // AFFLICTION, which stress alone does not carry.
    //
    // Both sides reached 100 stress in the same fight and afflicted the same
    // hero -- one Fearful, the other Hopeless. Stress was in step; the ROLL was
    // not. The resolve check runs independently on each machine and picks from
    // a weighted table, so identical stress guarantees only that both sides roll
    // the dice at the same moment, never that they agree on the result.
    //
    // Syncing it outside battle (PartyState, protocol 24) could not fix this:
    // that path is skipped while a battle is live, which is exactly when
    // afflictions happen. So the ids ride with the per-decision snapshot, where
    // the host is already authoritative.
    int32_t  affliction;          // Hero+0x1250, m_AfflictionTypeId
    int32_t  virtue;              // Hero+0x1254, m_VirtueTypeId
    int32_t  pending_affliction;  // Hero+0x1258
    int32_t  pending_virtue;      // Hero+0x125C
    int32_t  mind_trait;          // Hero+0x124C, which affliction/virtue it is
    // Carried so the guest can LABEL what it is watching.
    //
    // The snapshot existed only to be compared -- names were pointless when both
    // sides had the same battle and only the numbers mattered. But the guest now
    // watches fights it is not in, and an unlabelled list of guids and hit points
    // is not watching anything. Sixteen bytes covers "Bone Arbalist".
    char     name[16];
};

struct SnapshotMsg {
    uint32_t seq;        // the decision index this state follows
    uint8_t  count;
    uint8_t  pad[3];
    SnapshotActor actors[kMaxSnapshotActors];
};
#pragma pack(pop)

// v4: GameState and BattleStart messages, and names in the snapshot so the guest
// can render the host's battle rather than only diff it. Bumped so an old build
// refuses rather than misreading.
// v5: GuidMap. Monster guids differ between the two processes, so the wire
// now carries the host's numbering and the guest translates -- see guid_map.h.
// An older build must refuse rather than keep resolving guids to the wrong
// monsters, which is what it was doing.
// v6: PartyPos, so corridor fights -- which fire at a spot, not on entry -- can
// reach the guest.
// v7: TileFight -- fights start from the raid screen's tile handling.
// v8: TileFight carries the heroes' positions.
// v9: PartyPos carries torchlight.
// v10: TrinketState.
// v11: ItemUse.
// v12: PartyState.
// v13: PartyPos carries the heroes' own x.
// v14: the save travels over the connection (SaveBegin/Chunk/End).
// v15: TileFight carries the host's torchlight at the step.
// v16: ResyncRequest (the FIX DESYNC button).
// v17: SaveBegin names the campaign, so the guest picks its own co-op slot.
// v18: Hello carries the mod version and the game build (HelloMsg).
// v19: BattleSurprise -- the host decides who is surprised.
// v20: TileFightMsg carries the host's tile record.
// v21: a move or pass on the mover's own turn is sent as an Action (kind Move).
// v22: DlcMissing -- the guest says it cannot load the campaign, and why.
// v23: the snapshot carries stress, so mental state cannot drift inside a fight.
// v37: EffectApply -- curio and trap effects (effect_sync.cpp).
// v38: Seats / SeatRequest -- teams and who commands each unit (seats.cpp);
//      RoundRng -- each round is rolled from the host's dice (initiative_sync.cpp).
// v39: up to three guests (a star through the host): PlayerAssign, SeatsMsg.present,
//      guests' Actions/RankMoves relayed by the host.
// v40: PartyPos carries each hero's walking speed; the guest's heroes walk along.
// v41: GameState says what the machine is doing about the turn and counts the
//      messages each way -- stalls are proven, not timed.
// v45: Cursor -- each player's mouse in the Hamlet, drawn as a dot for the others.
// v46: PlayerName / PlayerNames -- display names (player_names.cpp).
// v47: HamletInput -- the host's Hamlet, live on the guests (hamlet_mirror.cpp).
// v48: HamletInput and Cursor positions are in the game's layout units, not
//      fractions of the window -- players need not share a window shape.
//      HamletSave -- the host's estate saves, fingerprinted, so a guest can prove
//      its Hamlet is the host's (hamlet_mirror.cpp).
// v49: HamletScreen -- which Hamlet screen each game shows (the town, a building,
//      the game menu), so a guest whose screen has parted from the host's stops
//      taking the host's input (hamlet_mirror.cpp).
//      THE PASSWORD: before any message, a handshake proves both sides know the
//      session password, and every message after it is sealed (net_auth.h). The
//      wire is now [u32 length][record], not bare messages.
//      ResyncRequest carries why it was sent (ResyncReason) for the host's log.
//      HamletScreen carries the embark screens (quest map, provisions) and the
//      party picked there.
// v50: WaveStep -- the Farmstead's wave rolls and Onward (wave_sync.cpp);
//      ResyncReason::Wave.
// v51: TileFight carries the party's corridor position (party_pos).
// v52: GuidMap carries monsters held only in the party (summons raised this
//      round), at kPartyIndexBase + their order; up to 24 entries.
// v53: no new message -- HamletSave's fingerprint is computed differently
//      (hamlet_mirror.cpp MaskOwnBytes / RosterFingerprint), so a 1.1.0 game would
//      see every Hamlet save "differ" and reload; the versions must not mix.
// v54: (also) GuidMap's name_hash is the MONSTER'S CLASS ("brigand_cutthroat_A"),
//      not its display name, which is in each player's language (guid_map.cpp
//      IdentityHash) -- a 1.1.2 game would refuse every pairing with it.
//      (also) ResolveRng -- a resolve check in a fight is rolled from the host's dice.
// v56: TileFight carries the host's conditional encounter pick (cond_known, cond_index).
// v57: ActionMsg carries the acting monster's brain cooldowns (cd_count/keys/vals).
constexpr uint8_t kProtocolVersion = 65;   // 65: CampAsk.., PropAsk.. (guests use camping skills, traps, curios); 64: SharedLog (every player's masked log); 63: SkillSelect (equipped skills changed in the dungeon); 62: ItemRefused (a guest hears why its item was not used); 61: HamletInput kMirrorDecide (the host answered its Embark warning); 60: a turn's start (bleed, blight, Death's Door) from the host's dice
// 59: the host's random salt ("DDS1") + Steam invite codes in the handshake
// 58: the party inventory's slot layout follows the host
// 57: decisions carry monster-brain cooldowns (Farmstead Foreman)

struct PlayerAssignMsg { uint8_t player; uint8_t pad[3]; };

// The guest could not load the host's campaign. Sent so the host reads the same
// sentence rather than watching a guest that never arrives.
struct DlcMissingMsg { char text[200]; };
void SendDlcMissing(const DlcMissingMsg& m);

// The first thing each side sends. Its layout must NEVER change: it is how two
// different versions of the mod recognise each other, and Hello is read whatever
// protocol version its header claims.
struct HelloMsg {
    char     mod_version[16];   // DDCOOP_VERSION
    uint32_t protocol;          // kProtocolVersion
    uint32_t game_stamp;        // Darkest.exe link time stamp
    uint32_t game_image;        // Darkest.exe image size
};

// Why the two games cannot play together, for the panel. False when they can
// (or nobody has connected yet).
bool PeerVersionMismatch(char* text, size_t cap);
// The other player's mod version, once its Hello has arrived ("" before).
const char* PeerModVersion();

// Role comes from DD_COOP_ROLE, the same variable the single-instance bypass
// uses, so one launcher setting decides everything about a process.
Role CurrentRole();

// The panel chooses the role by what the player does: Host a game makes this
// process the host, Join makes it the guest.
void SetRole(Role r);
// Called by SetRole once the panel has chosen a role (parts that only install
// for one role hook in here).
void SetOnRoleChosen(void (*fn)(Role));
const char* RoleName(Role r);

// Host binds the port; guest sends to host_ip:port. Non-blocking; safe to call
// from the game's frame tick.
bool NetStart(uint16_t port, const char* host_ip);

// From the in-game panel. Connect: a guest dials host_ip:port, a host starts
// listening on port -- either way replacing whatever was there, without
// shutting Winsock down. Disconnect: close everything and stop the automatic
// retrying until Connect is pressed again.
bool NetConnect(const char* host_ip, uint16_t port);
void NetDisconnect();
bool NetManuallyOff();
bool NetListening();
void NetTarget(char* ip, size_t ip_cap, int* port);
bool NetValidIp(const char* ip);
// This PC's IPv4 addresses, for a host to give its guest.
int NetLocalAddresses(char (*out)[64], int max);
void NetStop();
// DEVELOPER TEST ONLY ([diag] test_lag_ms / test_jitter_ms): hold every outgoing
// message this long, as a slow connection would. 0 = off.
void NetSetTestLag(int lag_ms, int jitter_ms);
// Round trip to a player, in ms, for the panel's ping meter; -1 until measured.
// Host: player 1..3; guest: 0 = the host. Shown only -- nothing decides by it.
int NetPingMs(uint8_t player);
// Host: how many of a player's reports have said "in a battle" (counted on
// arrival, never reset) -- whether it was in this fight, without missing a report.
uint32_t NetBattleReports(uint8_t player);

// Drain and dispatch anything that has arrived. Call once per frame.
void NetPoll();

// Host -> guest. No-ops on the guest, or if the transport is not up.
void SendBattleSeed(uint32_t seed);
void SendAction(const ActionMsg& a);
void SendStateSnapshot(const SnapshotMsg& m);

// Host -> guest, once a campaign is loaded: the Workshop mods it requires.
//
// Mods add and renumber actors and skills, which are exactly what the wire
// protocol keys on. Two installs disagreeing about mods do not desync loudly --
// they resolve the same id to different content -- so the list is exchanged and
// checked rather than assumed.
// Host -> guest: the host's campaign has just been written and copied into the
// guest's profile; re-adopt it.
//
// Sent at the two boundaries that matter -- entering a campaign, and embarking.
// Between those the guest's copy is allowed to go stale, because nothing it
// does with a stale copy affects anything. The moment a raid begins, though,
// party composition and actor guids have to agree, and the only thing that has
// ever produced that agreement is both sides holding the same save.
struct ResyncMsg {
    int32_t reason;    // 0 campaign entered, 1 embarking
    int32_t profile;   // which profile_N the guest should adopt
    // The save carries a fight in progress: which place in the turn order (counting
    // living units only) the last finished turn has in it. kFightTurnLast = the
    // round's last place; kFightTurnNone = no fight, or not known. See
    // battle_probe.cpp "A LOADED FIGHT RESUMES A TURN BACK".
    int32_t fight_turn;
};
constexpr int32_t kFightTurnNone = -1;
constexpr int32_t kFightTurnLast = 254;
void SendResync(const ResyncMsg& m);
// Guest -> host: please send the save again so this side can rejoin. The reason
// is for the host's log (a request with no payload is the button).
enum class ResyncReason : uint8_t {
    Button = 0,     // the player pressed FIX DESYNC
    Hamlet,         // the Hamlet's estate check found a difference
    FightStall,     // a fight stopped waiting on something that never came
    TileFight,      // a fight that never started on this side
    PartyOrder,     // the heroes are in a different order here
    Test,           // a developer test
    Wave,           // a Farmstead wave came out differently here
    Lineup,         // this fight began with other monsters than the host's
    MindState,      // a hero became afflicted/virtuous outside a fight, on the host only
    DeathsDoor,     // a hero reached Death's Door outside a fight on one side only
};
struct ResyncRequestMsg { uint8_t reason; uint8_t pad[3]; };
void SendResyncRequest(ResyncReason why = ResyncReason::Button);

// Who is surprised, as the host's battle decided it: Battle+0x12C, the value
// RaidDisplay::UpdateBattleState reads at bs_before_surprise (1 = the party,
// 2 = the monsters, 0 = nobody). Each game decides it on its own while building
// the battle, and they disagreed: the guest's party was surprised and shuffled
// while the host's monsters were, and the fight diverged from the first turn.
struct BattleSurpriseMsg {
    int32_t surprise;
    int32_t reserved;
};
void SendBattleSurprise(const BattleSurpriseMsg& m);

// Host -> guest: the party is retreating from the fight.
//
// Retreat worked perfectly on the host and did not happen at all on the guest,
// which left one game walking away from a fight the other was still in -- the
// widest divergence this mod can produce, since the two are no longer even in
// the same kind of scene.
//
// The host is the only one who may decide this. Retreat can FAIL in this game,
// and a guest that ran its own attempt would roll its own dice: one side would
// escape while the other stayed and fought. So the guest is not told "try to
// retreat", it is told "the party retreated", and it performs the engine's own
// Battle::CampaignPartyRetreat to match.
struct PartyRetreatMsg {
    int32_t reason;     // 0 = the player pressed it; room for "fled", "scouted"
    int32_t reserved;
};
void SendPartyRetreat(const PartyRetreatMsg& m);

// Host -> guests: the host pressed Retreat on this hero's turn and the roll FAILED
// (2026-11-10). A failed retreat spends the hero's turn, and nothing crossed: the
// host's game moved on while every guest still waited on that hero ("Player 3's
// fight is on unit 2, this one on unit 419"). Each guest now runs the engine's own
// attempt at that turn with the host's dice and failure count, so it fails the same
// way, UI and all. A success crosses as PartyRetreat, as before.
struct RetreatFailedMsg {
    uint32_t guid;        // the hero whose turn it was, in the host's numbering
    int32_t dice;         // the retreat stream's state just before the host's roll
    int32_t fails;        // Battle+0x208, failed attempts before the host's roll
    int32_t reserved;
};
void SendRetreatFailed(const RetreatFailedMsg& m);

// Host -> guest: the campfire screen opened or closed.
//
// The guest could not leave a campfire: that screen is covered by the follower
// hold, so the clicks needed to close it were swallowed by the very thing that
// keeps the guest following. This does not drive the guest's camp screen -- the
// camp owns supplies, buffs and stress, and driving it from outside is how one
// gets applied twice -- it hands the player their input back so they can close
// it themselves.
struct CampStateMsg {
    int32_t open;         // 1 opened, 0 closed
    int32_t phase;        // the host's Raid+0x5118 camp phase (see camp_probe.cpp)
    int32_t rules_state;  // the host's Rules RNG state as it entered that phase
    int32_t reserved;
};
void SendCampState(const CampStateMsg& m);

// Where a player's mouse is, as a fraction of the game's 1920x1080 layout frame
// (0..65535 each way; window_label.h), so the others can draw it on the same
// spot whatever their window's size and shape. visible 0: that player has
// left the Hamlet. Not counted as traffic (CountedMsg): it says nothing about the
// game, and must not keep a link from ever looking quiet.
struct CursorMsg {
    uint8_t  player;
    uint8_t  visible;
    uint16_t x;
    uint16_t y;
    uint16_t reserved;
};
void SendCursor(const CursorMsg& m);

// Display names (player_names.h). Shown on screen only, never logged.
struct PlayerNameMsg {
    uint8_t player;
    char    name[24];
    uint8_t pad[3];
};
struct PlayerNamesMsg {
    char names[8][24];      // per player number (seats.h kMaxPlayers)
};
void SendPlayerName(const PlayerNameMsg& m);
void SendPlayerNames(const PlayerNamesMsg& m);

// One of the host's inputs in the Hamlet (hamlet_mirror.h). x, y: the game's own
// 1920x1080 layout units x 16 (the same on every window shape; may be outside
// the layout, in a window's black bars); value: the wheel's y or the key's SDL
// keycode.
struct HamletInputMsg {
    uint8_t  kind;      // remote.h MirrorKind
    uint8_t  pad;
    int16_t  x;
    int16_t  y;
    uint16_t pad2;
    int32_t  value;
};
void SendHamletInput(const HamletInputMsg& m);

// The host's game saved one of the estate files while in the Hamlet: which file
// (hamlet_mirror.cpp's list), its size, and its fingerprint.
struct HamletSaveMsg {
    uint8_t  file;
    uint8_t  pad[3];
    uint32_t size;
    uint64_t print;
};
void SendHamletSave(const HamletSaveMsg& m);

// Which Hamlet screen a game shows. inside: the town has a building open or
// opening, building: which one (TownDisplay +0x6050, a name hash -- often
// negative). menu: the game menu
// (Escape) is up. Host -> guests: the host's screen, in order with its input.
// Guest -> host: the guest's own, and whether it has stopped following.
struct HamletScreenMsg {
    uint8_t player;     // set by the receiver from the connection
    uint8_t menu;
    uint8_t parted;     // guest: its screen is not the host's, input is not replayed
    uint8_t inside;
    int32_t building;
    uint8_t stage;      // the embark screens: 0 none, 1 the quest map, 2 provisions
    uint8_t pad[3];
    uint32_t party[4];  // on an embark screen: the party's heroes (Actor guid, 0 empty)
    char names[4][16];  // ...and their names, for the guests' banner
};
void SendHamletScreen(const HamletScreenMsg& m);

// Host -> guests: one of the Farmstead's wave rolls (wave_sync.cpp). kind says
// which engine call; waves is WaveLogic+0x26C at its start and arg the call's own
// argument (the wave a next area is picked for), which together name the roll on
// both machines. pre/post: the Rules dice stream's state around the call; result:
// what it decided. Onward is sent once the host's move to the next area is made.
enum class WaveKind : uint8_t {
    Onward = 1, Pick, Bag, Count, Move, Action, Battle, Teleport,
};
struct WaveStepMsg {
    uint8_t kind;       // WaveKind
    uint8_t pad[3];
    int32_t waves;
    int32_t arg;
    int32_t pre;
    int32_t post;
    int32_t result;
};
void SendWaveStep(const WaveStepMsg& m);

// Host -> guest: Camping::PerformCampingSkill(camp, party, loot, performer, skill,
// target) ran. Indices are party positions, which the camp does not reorder.
struct CampSkillMsg {
    uint32_t performer;   // index into Raid+0x08 (the party)
    int32_t  skill_id;    // the hero's camping skill id (Hero+0x13AC when chosen)
    uint32_t target;      // index into the party
    int32_t  rules_state; // the host's Rules RNG state just before the call
};
void SendCampSkill(const CampSkillMsg& m);

// Host -> guest: Actor_MoveSkill(battle, hero, destination) ran outside a fight --
// the player dragged a hero to another rank in a hallway.
struct HallwayMoveMsg {
    uint32_t guid;
    int32_t  dest;   // the rank index Actor_MoveSkill was given
};
void SendHallwayMove(const HallwayMoveMsg& m);

// Host -> guest: Area+0x110 (the "knowledge" save key) for every area of the raid, in
// Raid+0x740 order. The guest only ever raises its own, through Area::SetKnowledge.
constexpr int kMaxAreas = 256;
struct AreaKnowledgeMsg {
    uint16_t count;
    uint16_t pad;
    uint8_t  knowledge[kMaxAreas];
};
void SendAreaKnowledge(const AreaKnowledgeMsg& m);

// Host -> guest: the party inventory (Raid+0x218) as totals per item.
constexpr int kMaxSupplyKinds = 48;
struct PartySuppliesMsg {
    uint16_t count;
    uint16_t pad;
    struct Kind {
        int32_t type_hash;   // Item+0x44
        int32_t id;          // Item+0x88
        int32_t amount;      // the sum of Item+0x00 over every stack of this kind
        char type[32];       // Item+0x04 ("provision", "gold", "trinket")
        char name[48];       // Item+0x48 -- with type, what the guest builds a missing item from
    } kinds[kMaxSupplyKinds];
};
void SendPartySupplies(const PartySuppliesMsg& m);

// Host -> guest: the party inventory slot by slot -- what each slot holds and how
// many. The totals above keep the counts right; this keeps them in the same places,
// so moving an item on the host's screen moves it on every guest's.
constexpr int kMaxLayoutSlots = 32;
struct PartyLayoutMsg {
    uint16_t count;          // slots in the inventory
    uint16_t pad;
    struct Slot {
        int32_t type_hash;   // Item+0x44 (0 with amount 0: an empty slot)
        int32_t id;          // Item+0x88
        int32_t amount;      // Item+0x00
    } slots[kMaxLayoutSlots];
};
void SendPartyLayout(const PartyLayoutMsg& m);

// Host -> guest: the area the party just entered.
//
// Both name and index travel. The name (Area+0x18) is what the two machines
// demonstrably agree on; the index into the Raid's area vector is what survives
// a procedurally generated map where authored names may not exist. Requiring
// both to match on arrival turns either kind of drift into a refusal rather than
// a party moved into the wrong room.
struct AreaMoveMsg {
    char    name[16];
    int32_t index;
};
void SendAreaMove(const char* name, int index);

// The party's position within its current area (Raid+0x294, the float the
// engine turns into "areatile" when it saves). Area moves only say WHICH room
// or corridor; a corridor fight triggers at a point along it.
struct PartyPosMsg {
    int32_t index;   // area, as an index into Raid+0x740 (same as AreaMove)
    float   pos;
    // Raid+0x5F14. Light scales damage, crit and surprise, so a guest in a
    // different light fights a subtly different battle from the same rolls.
    float   torch;
    // Each hero's own x (Hero+0xA64), in party order. Raid+0x294 moves the
    // raid's position but not the hero figures: the guest's heroes stood at 780
    // while the host's walked to 1261, and a fight then formed with a 481-unit
    // jump and the camera left behind.
    uint8_t hero_n;
    uint8_t pad[3];
    float   hero_x[4];
    // Each hero's walking speed along x (Hero+0xA7C), so the guest's figures can
    // walk WITH the host's instead of being stood at each new position (v40).
    float   hero_vx[4];
};
void SendPartyPos(int index, float pos, float torch, const float* hero_x,
                  const float* hero_vx, int hero_n);

struct TileFightMsg {
    int32_t  area_index;   // into Raid+0x740
    int32_t  tile_index;   // record in that area's content vector (200 bytes each)
    int32_t  type;         // Tile+0xA0, checked on arrival
    uint32_t knowledge;    // HandleTileContents' third argument
    char     area_name[16];
    // Where each hero stood when the host stepped on the tile, by guid. The
    // encounter starter lines the party up from the lead hero's position, so a
    // guest whose heroes stand elsewhere fights with the camera off to one side.
    uint8_t  hero_count;
    uint8_t  pad[3];
    struct Hero { uint32_t guid; float x; float y; } heroes[4];
    // Raid+0x5F14 right after the step. Stepping onto the tile burns torch in
    // the same frame the fight starts, and torch updates stop once a fight
    // is live -- so the guest rolled surprise in the light of the step
    // before, and one side was surprised while the other was not.
    float    torch;
    // The host's whole tile record (200 bytes) as it was BEFORE its handler ran.
    // The guest's copy of the map can drift: a hallway battle on the host was a
    // trap/obstacle (type 4) on the guest, so the guest refused and sat out the
    // fight. The encounter starter (rva 0x7707D0) reads the type and the scalar
    // fields +0x54, +0x58, +0xA4, +0xA8; the guest adopts those from here and
    // logs every other field that differs, so the cause can be found.
    uint8_t  record[200];
    // Raid+0x294 at the step: the party's place along the corridor. On the frame
    // after a fight starts, the battle screen reads the tile under it and goes back
    // to exploring unless that tile is a fight (decomp of RaidDisplay::Update,
    // display state 4 -> 5 -> 2). A guest trailing the host (walking speed 600)
    // still stood on the tile before, and its fight never started (2026-10-24).
    float    party_pos;
    // v56: THE HOST'S CONDITIONAL ENCOUNTER (2026-12-07). A hallway fight can be
    // replaced by a "conditional" one (The Collector when the bag is full, the
    // Shambler in darkness): the chooser at rva 0x5F7250 rolls that on the RULES
    // stream from the bag's fill and the torch, and the engine stores the pick in
    // the tile at +0xA4 (-1 = none). The guests' Rules stream and bag differ, so the
    // host fought The Collector while both guests fought Deep Stingers. cond_known:
    // the host's chooser ran inside the step (corridor fights); cond_index: the
    // tile's +0xA4 after it, the value a saved game carries.
    uint8_t  cond_known;
    uint8_t  pad2[3];
    int32_t  cond_index;
};
constexpr int kTileFightHeroes = 4;
constexpr int kTileRecordBytes = 200;
void SendTileFight(const TileFightMsg& m);

constexpr int kTrinketHeroes = 4;
constexpr int kTrinketSlots = 4;
struct TrinketStateMsg {
    uint8_t count;
    uint8_t pad[3];
    struct Hero {
        uint32_t guid;           // hero guids match across machines (saved roster)
        uint8_t  n;
        uint8_t  pad[3];
        int32_t  ids[kTrinketSlots];        // Item+0x88, the trinket id
        char     names[kTrinketSlots][32];  // Item+0x48, for the log
    } heroes[kTrinketHeroes];
};
void SendTrinketState(const TrinketStateMsg& m);

struct ItemUseMsg {
    uint32_t guid;      // the hero it was used on
    int32_t  id;        // Item+0x88
    int32_t  mode;      // HeroUseItem's last argument
    char     type[16];  // Item+0x04, e.g. "provision"
    char     name[32];  // Item+0x48, for matching and the log
    // In a fight: the hero whose turn it was used in (0 outside fights). The
    // receiver uses it when ITS game reaches that hero's turn, not before (v40).
    uint32_t turn_guid;
};
void SendItemUse(const ItemUseMsg& m);

// The host did not use an item a guest asked for (item_sync.cpp RunRequests):
// sent to that guest only, whose hero says why.
constexpr uint8_t kItemRefusedFight = 1;     // a fight started first
constexpr uint8_t kItemRefusedNotYours = 2;  // the hero is not that player's
constexpr uint8_t kItemRefusedNoneLeft = 3;  // the party has none left
constexpr uint8_t kItemRefusedByGame = 4;    // the game itself said no
struct ItemRefusedMsg {
    uint32_t guid;      // the hero it was for
    char     name[32];  // the item, as in ItemUseMsg
    uint8_t  why;       // kItemRefused*
};
void SendItemRefused(uint8_t player, const ItemRefusedMsg& m);

// A hero's equipped combat skills, after the host changed them outside a fight
// (skill_select.cpp): the class's skill slot numbers, in the host's order.
struct SkillSelectMsg {
    uint32_t guid;      // the hero
    uint8_t  count;     // how many of slots[] are used
    uint8_t  slots[8];
};
void SendSkillSelect(const SkillSelectMsg& m);

// A guest's trap or curio (prop_ask.cpp). The thing is named by area, name and place.
struct PropAskMsg {
    uint32_t id;
    uint32_t hero;
    int32_t  area;
    uint32_t name;
    float    x;
    uint32_t item_type;   // the game's hashes; only with use 1
    uint32_t item_id;
    uint8_t  use;         // 0 by hand, 1 with an item, 2 disarm
};
void SendPropAsk(const PropAskMsg& m);
struct PropAnswerMsg {
    uint32_t id;
    uint32_t hero;
    uint8_t  why;         // 0: done
};
void SendPropAnswer(uint8_t player, const PropAnswerMsg& m);
struct PropDoneMsg {
    int32_t  area;
    uint32_t name;
    float    x;
};
void SendPropDone(const PropDoneMsg& m);

// A guest's camping skill (camp_ask.cpp). Heroes by guid; the skill by the game's id hash.
struct CampAskMsg {
    uint32_t id;          // the guest's number for this request; the answer carries it
    uint32_t performer;
    uint32_t skill_id;
    uint32_t target;      // 0: the skill needs none
};
void SendCampAsk(const CampAskMsg& m);
struct CampAnswerMsg {
    uint32_t id;
    uint32_t performer;
    uint8_t  why;         // 0: done
};
void SendCampAnswer(uint8_t player, const CampAnswerMsg& m);

// A piece of a player's log (shared_log.cpp): one byte, whose log, then the text. A guest
// sends its own; the host stamps the sender's seat on it and passes it on.
constexpr size_t kSharedLogMax = 60000;
void SendSharedLog(uint8_t player, const char* text, size_t len);

// A curio or trap put an effect on one of the host's heroes (effect_sync.cpp):
// Raid::QueueEffect's arguments, with the Effect by name and the host's seed.
struct EffectApplyMsg {
    uint32_t target;     // hero guid
    uint32_t source;     // actor guid (the hero itself for a curio)
    int32_t  seed;       // the roll the host's application used
    uint8_t  flag;
    uint8_t  reserved[3];
    uint32_t p7, p8, p9; // QueueEffect's remaining arguments, passed through
    char     name[64];   // Effect+0
};
void SendEffectApply(const EffectApplyMsg& m);

// The host is about to process its effect queue: the state of the RNG stream the
// processor rolls resistances and chances from, so the guest's roll is the same.
struct EffectProcessMsg {
    int32_t stream_state;
    uint8_t used_raid_stream;   // 1: Raid+0x4B88, 0: the global Rules stream
    uint8_t reserved[3];
};
void SendEffectProcess(const EffectProcessMsg& m);

// A dungeon step ticked one hero's DOTs (effect_sync.cpp): the engine's per-step
// tick 0x60A350(raid, hero, flag, &global), with the state of the stream it rolls.
struct DotTickMsg {
    uint32_t hero;          // guid
    int32_t  stream_state;
    uint8_t  flag;          // the tick's third argument, passed through
    uint8_t  reserved[3];
};
void SendDotTick(const DotTickMsg& m);

// Teams and seats (seats.h), host -> guests: the whole table, every time.
constexpr int kMaxSeatUnits = 16;
struct SeatsMsg {
    uint8_t team[8];        // seats.h Team, per player number (seats.h kMaxPlayers)
    uint8_t count;
    uint8_t present;        // bit per player number: who is connected
    uint8_t pad[2];
    struct Unit {
        uint32_t guid;      // the host's (wire) guid
        uint8_t  seat;      // player number, or kGameSeat
        uint8_t  is_hero;
        uint8_t  pad[2];
    } units[kMaxSeatUnits];
};
void SendSeats(const SeatsMsg& m);

// Both ways. Host -> guest: release this unit for player `to`. Guest -> host:
// released (asked or not), give it to `to`.
struct SeatRequestMsg {
    uint32_t guid;          // wire guid
    uint8_t  to;
    uint8_t  pad[3];
};
// `to_player`: the host sends a release request to that unit's owner only.
void SendSeatRequest(const SeatRequestMsg& m, uint8_t to_player = 0xFF);

// The host's Battle stream state just before a round's initiative roll
// (initiative_sync.cpp), keyed by (decision clock, rolls since that decision).
struct RoundRngMsg {
    uint32_t clock;
    uint32_t sub;
    int32_t  battle_state;
};
void SendRoundRng(const RoundRngMsg& m);

// The host's dice (both streams) as a turn's start begins: bleed, blight and the death roll of a hero
// at Death's Door (turn_dice_sync.cpp), keyed by (decision clock, turn starts since that decision).
struct TurnDiceMsg {
    uint32_t clock;
    uint32_t sub;
    uint32_t turn_index;     // the battle's current actor index, as a check
    int32_t  battle_state;
    int32_t  rules_state;
};
void SendTurnDice(const TurnDiceMsg& m);

// The host's dice just before a hero's resolve check in a fight
// (resolve_sync.cpp), keyed by (decision clock, checks since that decision).
struct ResolveRngMsg {
    uint32_t clock;
    uint32_t sub;
    uint32_t hero;          // the hero tested, host numbering
    int32_t  battle_state;
    int32_t  rules_state;
};
void SendResolveRng(const ResolveRngMsg& m);

// Out-of-fight HP and stress. Traps, curios, hunger and camping change them on
// the host only; a fight then started from different numbers on each side.
struct PartyStateMsg {
    uint8_t count;
    uint8_t pad[3];
    // MENTAL STATE TRAVELS AS ITS OWN FIELDS, not as a stress number.
    //
    // Stress was synced by writing the float at Hero+0x128C, and a guest's
    // Vestal duly showed 100 stress and no affliction. Affliction is not a
    // consequence of the number: the engine's resolve check writes these ids
    // when it fires, and copying the number arrives after that check has
    // already not happened on the guest.
    //
    // So the host sends what it resolved to, and the guest adopts it. The guest
    // must never run the check itself -- it would roll its own dice and could
    // land on a different affliction, which is a desync dressed up as a fix.
    struct Hero {
        uint32_t guid;
        float hp;
        float stress;
        // WHERE IT STANDS. Party order is not fixed: a player can move a hero
        // back into position in a hallway, and that reorder never crossed the
        // wire -- the host had Thorel in slot 0 while the guest had Cosin, so
        // every turn afterwards belonged to a different hero on each screen.
        // Rank travels now so the two can at least tell they disagree.
        uint16_t rank_mask;
        uint16_t pad2;
        int32_t trait;             // Hero+0x124C, the affliction/virtue chosen
        int32_t affliction;        // Hero+0x1250, m_AfflictionTypeId
        int32_t virtue;            // Hero+0x1254, m_VirtueTypeId
        int32_t pending_affliction;// Hero+0x1258
        int32_t pending_virtue;    // Hero+0x125C
    } heroes[4];
};
void SendPartyState(const PartyStateMsg& m);

// A save file in pieces. Payloads are capped by the 16-bit length in the
// message header, so a chunk carries at most kSaveChunkData bytes.
constexpr uint32_t kSaveChunkData = 32768;
struct SaveBeginMsg {
    uint32_t sync_id;
    uint32_t file_count;
    uint64_t campaign_id;   // the host's id for this campaign (coop_slots.h)
    char     label[48];     // its estate name, for the guest's panel
};
struct SaveChunkHeader {
    uint32_t sync_id;
    char     name[48];   // plain file name, e.g. persist.game.json
    uint32_t total;      // the whole file's size
    uint32_t offset;
    uint32_t len;        // bytes following this header
};
struct SaveEndMsg { uint32_t sync_id; uint32_t file_count; uint32_t total_bytes; };
void SendSaveBegin(const SaveBeginMsg& m);
void SendSaveChunk(const SaveChunkHeader& h, const char* data);
void SendSaveEnd(const SaveEndMsg& m);

// One actor shifting rank -- a move skill, or a knockback.
//
// The fourth decision type, and the one that was never sent. Battle::
// Actor_MoveSkill takes an actor and a signed rank shift; it carries no skill
// pointer and no target vector, so it does not fit ActionMsg and was left as
// observation only. The cost showed up in play: ranks drifted apart the first
// time anything moved, and after that the two parties were in different orders,
// so the players were choosing between different arrangements of the same
// heroes.
//
// Keyed by guid, like everything else, because rank is exactly the thing under
// dispute.
struct RankMoveMsg {
    uint32_t guid;
    int32_t  amount;
};
void SendRankMove(uint32_t guid, int amount);

// Host -> guest: which guid the host uses for each actor-array slot.
struct GuidMapMsg;
void SendGuidMap(const GuidMapMsg& m);

// Consume a rank shift the other machine made for this actor. False when none
// has arrived.
bool TakeRemoteRankMove(uint32_t guid, int* amount);

struct ModListMsg;
void SendModList(const struct ModList& m);

// Host -> guest, whenever the host's position changes.
void SendGameState(const GameStateMsg& m);

// The last state the peer reported, for the overlay. `have` is false until one
// arrives, so the panel can say "not connected" rather than claiming the peer is
// at the front end.
bool PeerGameState(GameStateMsg* out);

// Is the other side in a fight right now? False when it has never reported --
// the safe reading, since a peer that has said nothing cannot answer for a turn.
bool PeerInBattle();

// Host -> guest, once when a fight begins.
void SendBattleStart(const BattleStartMsg& m);

// Seed received from the host, or 0. The guest's RNG hook applies this.
uint32_t ReceivedBattleSeed();

bool NetIsUp();

// Is a peer connected right now? Lets the turn gate tell "still thinking" from
// "gone", so it can wait as long as the other player needs instead of guessing
// with a timeout.
bool NetPeerConnected();          // ANY other player is connected

// --- several players (a star: guests connect to the host only) ---------------
constexpr uint8_t kNetAllPlayers = 0xFF;
uint8_t NetMyPlayer();                       // host 0; a guest, what the host assigned
// Host: is this player's game connected (0, the host, always is). A guest knows
// only itself and the host; seats.cpp has everyone, from the host.
bool NetPlayerConnected(uint8_t player);
// That player's last reported position (host: any guest; guest: only the host, 0).
bool PlayerGameState(uint8_t player, GameStateMsg* out);
// Nothing is on its way between this machine and that player (the host is player
// 0; a guest only has the host): its last report has seen everything sent to it,
// and everything it had sent has arrived here.
bool NetLinkQuiet(uint8_t player);
// Changes whenever any message other than a state report is sent or received.
uint32_t NetTrafficStamp();
bool NetPlayerInBattle(uint8_t player);
// The player whose message is being handled right now (or who just connected),
// or kNetAllPlayers outside a handler.
uint8_t NetCurrentPlayer();
// Narrow every send to these players (a bit per player number, or
// kNetAllPlayers). Returns the previous setting, to put back.
uint8_t NetSetSendMask(uint8_t players);
// Host: who the next campaign transfer goes to. resync.cpp adds the player that
// asked (or kNetAllPlayers at a campaign boundary) and takes the set when it
// sends; an empty set means everyone.
void NetAddCampaignTarget(uint8_t player);
uint8_t NetTakeCampaignTargets();
// Bumped on every new connection.
unsigned NetConnectCount();
// Players lost so far (DropPeer), for code that must react to a drop as an event.
unsigned NetDropCount();
// Host: why listening failed, in plain language; "" when it did not.
const char* NetHostError();

// HALF-LOADED GAMES DO NOT CONNECT (2026-12-29). Start-up (dllmain InitThread)
// says at its end whether the mod is whole -- the frame hook, which runs every
// per-frame job, is in. Until then, and for good if it is not, NetStart refuses
// (host and guest alike): a game whose sync is half installed only desyncs.
void NetSetModReady(bool ready);
bool NetModReady();

// Why the password handshake failed on this guest ("" when it did not), for the
// panel. Cleared by the next Host / Join.
const char* NetAuthError();

// Counts how many distinct peer connections this process has had.
//
// "Connected" is not enough to decide whether a wait is still meaningful: a
// guest that reconnects is a DIFFERENT session, and it cannot answer for a turn
// the previous one was asked about. The host sat forever on exactly that --
// "gate: still waiting for guid=279 (40s, peer connected)" -- because the new
// peer looked, to the gate, exactly like the old one still thinking.
unsigned NetPeerGeneration();

} // namespace ddc
