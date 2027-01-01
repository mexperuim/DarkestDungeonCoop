// movement.cpp -- the guest follows the host from room to room.

#include "movement.h"
#include "mem.h"
#include "seats.h"
#include "wave_sync.h"
#include "ini_gate.h"

#include <windows.h>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "MinHook.h"
#include "battle_probe.h"
#include "hover_probe.h"
#include "dd_offsets.h"
#include "game_state.h"
#include "log.h"
#include "net.h"

namespace ddc {
using namespace off;   // dd_offsets.h
namespace {

bool g_enabled = false;
char g_last_sent[16] = {};
unsigned long g_sent = 0;
unsigned long g_applied = 0;

// A move waiting for the end of the frame.
bool g_pending = false;
char g_pending_name[16] = {};
int g_pending_index = -1;

uintptr_t RaidObject() {
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    uintptr_t raid = 0;
    if (!base || !SafeCopy(base + off::kGlobal_Raid, &raid, sizeof(raid))) return 0;
    return raid;
}

// The name at Area+0x18, cleaned to printable.
bool AreaName(uintptr_t area, char* out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = 0;
    if (!area) return false;
    char raw[16] = {};
    if (!SafeCopy(area + off::kArea_Name, raw, sizeof(raw) - 1)) return false;
    for (size_t i = 0; i < sizeof(raw) - 1; ++i) {
        if (!raw[i]) break;
        if (raw[i] < 0x20 || raw[i] > 0x7E) { raw[i] = 0; break; }
    }
    if (!raw[0]) return false;
    strncpy_s(out, cap, raw, _TRUNCATE);
    return true;
}

uintptr_t CurrentArea() {
    const uintptr_t raid = RaidObject();
    if (!raid) return 0;
    uintptr_t area = 0;
    if (!SafeCopy(raid + off::kRaid_CurrentArea, &area, sizeof(area))) return 0;
    return area;
}

// Which slot of the area vector holds this Area?
int IndexOfArea(uintptr_t area) {
    const uintptr_t raid = RaidObject();
    if (!raid || !area) return -1;
    uintptr_t block = 0;
    if (!SafeCopy(raid + off::kRaid_AreaVector, &block, sizeof(block)) || !block) return -1;
    for (int i = 0; i < off::kRaid_AreaVectorMax; ++i) {
        uintptr_t v = 0;
        if (!SafeCopy(block + static_cast<size_t>(i) * 8, &v, sizeof(v))) break;
        if (v == area) return i;
    }
    return -1;
}

// The x the figure is DRAWN at, and the one that wins: on the guest a write to
// +0xA64 alone was back at the old value next frame (measured 2026-09-13; on the
// host the two are always equal). Battle rank placement (FUN_1405a3660) writes or
// tweens this field directly, so writing it is what the engine itself does.

// THE HERO'S MOVER (decomp\addr_1404788e0.txt, 2026-10-09). Hero+0xA64 is the
// start of a small steering record, floats unless noted:
//   +0xA64 position (3)    +0xA70 facing (3)      +0xA7C velocity (3)
//   +0xA88 force (3), consumed and zeroed by every update
//   +0xA94 target (3) / +0xAA0 stop distance / +0xAA4 arrived (byte): only used
//          in mode 1, the engine's "walk to this spot"
//   +0xAA8 forward push 800   +0xAAC backward push 400   +0xAB0 braking 400
//   +0xAB4 / +0xAB8 top speed forward / backward (400)
//   +0xABC keep-facing (byte)                      +0xAC0 mode (int)
// Actor::UpdateMovement (rva 0x47D770, per hero per frame from RaidDisplay::Update)
// copies the drawn position in, integrates (FUN_14035d6b0), copies it back out to
// +0x48, and switches the figure between standing and WALKING on whether the
// velocity is zero -- so a hero that is moved by its mover animates; one whose x is
// written does not.
// The engine's steering step: push `mover` toward `target`, matching the speed of
// whatever it follows, and stop pushing inside `stop`. RaidDisplay's exploring
// update (rva 0x7657A0) calls it every frame to make heroes 2-4 trail the hero in
// front; the guest uses it to make each hero trail the host's copy of itself.

// The party's hero actors, in the raid's order (Raid+0x08..+0x10).
int PartyHeroes(uintptr_t raid, uintptr_t* out, int cap) {
    uintptr_t b = 0, e = 0;
    if (!raid || !SafeCopy(raid + kRaid_PartyBegin, &b, 8) || !SafeCopy(raid + kRaid_PartyEnd, &e, 8) || !b || e < b)
        return 0;
    int n = 0;
    for (uintptr_t p = b; p < e && n < cap; p += 8) {
        uintptr_t a = 0;
        if (SafeCopy(p, &a, 8) && a) out[n++] = a;
    }
    return n;
}

// IS THIS SIDE'S OWN RANK-SWAP ANIMATION STILL PLAYING? After a hallway move the
// engine walks each hero's DRAWN x (Actor+0x48) to its new rank; writing positions
// meanwhile fights it and the party jitters. This used to be "700 ms after the
// move" -- a guess at the animation's length, too short on a slow frame, too long
// on a fast one. Now the figures say it: playing while any drawn x still changes
// from one frame to the next. Updated once a frame (PollMovement).
//
// A move that changes no figure's place never animates: after the move, a few
// frames with nothing moving end it too, so the walk sync is never held up.
bool g_tween_playing = false;

void UpdateHallwayTween() {
    static unsigned long seen_move = 0;
    static float last[4] = {};
    static bool moved = false;
    static int still = 0;
    const unsigned long mv = LastHallwayMoveTick();
    const uintptr_t raid = RaidObject();
    uintptr_t heroes[4] = {};
    const int hn = raid ? PartyHeroes(raid, heroes, 4) : 0;
    float cur[4] = {};
    for (int i = 0; i < hn; ++i) SafeCopy(heroes[i] + kHero_DrawX, &cur[i], sizeof(float));
    if (mv && mv != seen_move) {
        seen_move = mv;
        g_tween_playing = true;
        moved = false;
        still = 0;
        for (int i = 0; i < 4; ++i) last[i] = cur[i];
        return;
    }
    if (!g_tween_playing) return;
    bool changed = false;
    for (int i = 0; i < hn; ++i) {
        const float d = cur[i] - last[i];
        if (d > 0.01f || d < -0.01f) changed = true;
        last[i] = cur[i];
    }
    if (changed) { moved = true; still = 0; return; }
    // Stopped: one still frame after it moved, or a handful if it never started.
    if (++still >= (moved ? 2 : 10)) g_tween_playing = false;
}

uintptr_t AreaAtIndex(int index) {
    if (index < 0 || index >= off::kRaid_AreaVectorMax) return 0;
    const uintptr_t raid = RaidObject();
    if (!raid) return 0;
    uintptr_t block = 0;
    if (!SafeCopy(raid + off::kRaid_AreaVector, &block, sizeof(block)) || !block) return 0;
    uintptr_t v = 0;
    if (!SafeCopy(block + static_cast<size_t>(index) * 8, &v, sizeof(v))) return 0;
    return v;
}

} // namespace

// EVERY room's contents, once, when the raid begins: printed on every game, it shows at a glance
// whether their maps are the same.
// One line per room entered or fought in; tools\cove_full.py reads the "entered" line to know the
// party arrived.
void DumpArea(uintptr_t area, const char* when) {
    if (!area) return;
    char nm[16] = {};
    AreaName(area, nm, sizeof(nm));
    const char* side = (CurrentRole() == Role::Host) ? "host" : "guest";
    LogV("AREA DUMP (%s) \"%s\" %s -- obj=%p  battle live=%d  state=%d", side,
         nm[0] ? nm : "?", when, reinterpret_cast<void*>(area),
         BattleIsLive() ? 1 : 0, CurrentGameState());

}

// WHAT EACH TILE OF AN AREA HOLDS, as the engine's own type number (Area+0 is the
// array of 200-byte tile records, the type at +0xA0, an id at +0x50): 0 nothing,
// 1 a corridor fight, 10 a room fight, 9 an obstacle... One line per area in the
// verbose log, on both machines, so "the two maps disagree" can be read off by
// comparing the lines instead of being met at a fight.
// A tile's contents: what it holds, and what the engine rolled for it (tile_fight.cpp takes the
// same fields from the host's fight tile).
constexpr ptrdiff_t kTile_Copied[kAreaTileFields] = {kTile_Type, kTile_CurioId, kTile_MashIndex,
                                                     kTile_MashType, kTile_ConditionalPick, kTile_FightExtra};

void ReportAreaTiles(uintptr_t area, const char* when);

void SendTilesOf(uintptr_t area, const char* name, int index) {
    AreaTilesMsg m{};
    strncpy_s(m.name, sizeof(m.name), name, _TRUNCATE);
    m.index = index;
    uintptr_t b = 0, e = 0;
    if (!SafeCopy(area, &b, sizeof(b)) || !SafeCopy(area + 8, &e, sizeof(e)) || !b) return;
    for (uintptr_t t = b; t + kTile_Stride <= e && m.count < kMaxAreaTiles; t += kTile_Stride, ++m.count) {
        for (int f = 0; f < kAreaTileFields; ++f) {
            if (!SafeCopy(t + kTile_Copied[f], &m.tile[m.count][f], 4)) return;
        }
    }
    SendAreaTiles(m);
    ReportAreaTiles(area, "sent");
}

// Guest: the last contents the host sent, until the party enters that area here.
AreaTilesMsg g_tiles = {};

void TakeHostTiles(uintptr_t area) {
    char nm[16] = {};
    uintptr_t b = 0, e = 0;
    if (!g_tiles.count || !AreaName(area, nm, sizeof(nm)) || strcmp(nm, g_tiles.name) != 0 ||
        !SafeCopy(area, &b, sizeof(b)) || !SafeCopy(area + 8, &e, sizeof(e)) || !b || e < b) {
        return;
    }
    const int here = static_cast<int>((e - b) / kTile_Stride);
    if (here != g_tiles.count && g_tiles.count < kMaxAreaTiles) {
        Logf("map: \"%s\" has %d tile(s) here, the host's has %d -- the maps disagree", nm, here, g_tiles.count);
        g_tiles.count = 0;
        return;
    }
    for (int i = 0; i < g_tiles.count && i < here; ++i) {
        const uintptr_t t = b + static_cast<uintptr_t>(i) * kTile_Stride;
        int32_t mine[kAreaTileFields] = {};
        bool ok = true;
        for (int f = 0; f < kAreaTileFields && ok; ++f) ok = SafeCopy(t + kTile_Copied[f], &mine[f], 4);
        if (!ok || !memcmp(mine, g_tiles.tile[i], sizeof(mine))) continue;
        __try {
            for (int f = 0; f < kAreaTileFields; ++f) {
                *reinterpret_cast<volatile int32_t*>(t + kTile_Copied[f]) = g_tiles.tile[i][f];
            }
            LogV("map: tile %d of \"%s\" now holds what the host's does (type %d -> %d)", i, nm, mine[0],
                 g_tiles.tile[i][0]);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            Logf("map: tile %d of \"%s\" could not be written -- the maps disagree", i, nm);
        }
    }
    g_tiles.count = 0;
}

void ReportAreaTiles(uintptr_t area, const char* when) {
    char nm[16] = {};
    if (!area || !AreaName(area, nm, sizeof(nm))) return;
    uintptr_t b = 0, e = 0;
    SafeCopy(area, &b, sizeof(b));
    SafeCopy(area + 8, &e, sizeof(e));
    char line[400] = {};
    int w = 0;
    for (uintptr_t t = b; b && t + 200 <= e && w < 360; t += 200) {
        int type = 0;
        unsigned id = 0;
        SafeCopy(t + kTile_Type, &type, sizeof(type));
        SafeCopy(t + kTile_CurioId, &id, sizeof(id));
        if (id) w += sprintf_s(line + w, sizeof(line) - static_cast<size_t>(w), " %d:%08X", type, id);
        else    w += sprintf_s(line + w, sizeof(line) - static_cast<size_t>(w), " %d", type);
    }
    LogV("map tiles (%s, %s) %s:%s", CurrentRole() == Role::Host ? "host" : "guest", when, nm,
         line);
}

void ReportMapContents() {
    const uintptr_t raid = RaidObject();
    if (!raid) return;
    uintptr_t begin = 0, end = 0;
    if (!SafeCopy(raid + off::kRaid_AreaVector, &begin, sizeof(begin)) || !begin) return;
    SafeCopy(raid + off::kRaid_AreaVectorEnd, &end, sizeof(end));

    char line[512] = {};
    int w = 0;
    int filled = 0, total = 0;
    for (int i = 0; i < off::kRaid_AreaVectorMax; ++i) {
        const uintptr_t slot = begin + static_cast<size_t>(i) * 8;
        if (end && slot >= end) break;
        uintptr_t area = 0;
        if (!SafeCopy(slot, &area, sizeof(area)) || !area) break;
        char nm[16] = {};
        if (!AreaName(area, nm, sizeof(nm))) continue;
        // Non-zero DWORDs across the whole object, not one nominated field.
        // "How much is set in this room" is a question the wrong offset cannot
        // answer wrongly.
        unsigned int count = 0;
        for (size_t o = 0x20; o < 0x180; o += 4) {
            unsigned int v = 0;
            if (!SafeCopy(area + o, &v, sizeof(v))) break;
            if (v) ++count;
        }
        ++total;
        if (count) ++filled;
        ReportAreaTiles(area, "raid start");
        if (w < static_cast<int>(sizeof(line)) - 24) {
            w += sprintf_s(line + w, sizeof(line) - static_cast<size_t>(w), "%s=%u ",
                           nm, count);
        }
    }
    LogV("map contents (%s): %d of %d areas hold anything -- %s",
         CurrentRole() == Role::Host ? "host" : "guest", filled, total, line);
}

void InstallWalkGuide();

void InstallMovement(int enabled) {
    g_enabled = enabled != 0;
    if (!g_enabled) return;
    InstallWalkGuide();
    Logf("movement sync ON  -- host reports each area it enters (name from "
         "Area+0x%llX and index into the vector at Raid+0x%llX); the guest moves "
         "to match, and refuses if the two disagree",
         static_cast<unsigned long long>(off::kArea_Name),
         static_cast<unsigned long long>(off::kRaid_AreaVector));
}

void PrepareWalkGuide();

// Host, once a frame: has a guest just become able to take the party's place --
// connected, reached the dungeon, or come out of a fight? Whatever was said while
// it could not listen is said again THEN. (The area used to be repeated every 3 s
// and the position every second, in case.)
bool GuestJustArrived() {
    static unsigned seen_connects = 0;
    static int last_state[kMaxPlayers] = {};
    static bool last_battle[kMaxPlayers] = {};
    bool arrived = NetConnectCount() != seen_connects;
    seen_connects = NetConnectCount();
    for (uint8_t p = 1; p < kMaxPlayers; ++p) {
        GameStateMsg g{};
        const bool have = PlayerGameState(p, &g);
        const int st = have ? g.state : -1;
        const bool fighting = have && g.in_battle != 0;
        if (st == 8 && (last_state[p] != 8 || (last_battle[p] && !fighting))) arrived = true;
        last_state[p] = st;
        last_battle[p] = fighting;
    }
    return arrived;
}

void PollMovement() {
    if (!g_enabled) return;
    UpdateHallwayTween();
    PrepareWalkGuide();
    // The area the party stands in, each time it changes and a little later
    // (whatever fills an area on arrival has run by then).
    if (CurrentGameState() == 8) {
        static uintptr_t seen = 0;
        static int countdown = 0;
        const uintptr_t here = CurrentArea();
        if (here != seen) {
            seen = here;
            countdown = 120;
            ReportAreaTiles(here, "entered");
        } else if (countdown > 0 && --countdown == 0) {
            ReportAreaTiles(here, "settled");
        }
    }
    const bool guest_arrived = CurrentRole() == Role::Host && GuestJustArrived();

    // Once per raid, on BOTH sides -- the host reports it too, which is what
    // makes the comparison possible.
    {
        static bool reported = false;
        const int st = CurrentGameState();
        if (st != 8) {
            reported = false;
        } else if (!reported) {
            reported = true;
            ReportMapContents();
        }
    }

    // DUMP THE WHOLE AREA OBJECT instead of watching one guessed field.
    //
    // Area+0xA8 was the fourth guess and it is as wrong as the other three: the
    // HOST reports "0 of 15 areas hold anything" while it is standing in a room
    // with four monsters in it. A field that reads zero on the machine that
    // definitely has the content is not the content. Every conclusion drawn from
    // it -- "the guest's rooms are empty" -- was drawn from a field that is
    // empty on both sides, always.
    //
    // So stop nominating offsets. Two dumps answer it by subtraction:
    //
    //   same machine, before and after a fight ignites  -> which field is the
    //                                                      fight (an effect)
    //   host vs guest, same room, both just entered     -> which field the guest
    //                                                      is missing (the cause)
    //
    // Keyed on the room NAME, because the two processes have different pointers
    // for the same room.
    {
        static uintptr_t watched = 0;
        static bool was_live = false;
        const uintptr_t here = CurrentArea();
        if (here) {
            const bool live = BattleIsLive();
            if (here != watched) {
                watched = here;
                was_live = live;
                DumpArea(here, live ? "entered (already fighting)" : "entered");
            } else if (live != was_live) {
                was_live = live;
                DumpArea(here, live ? "battle IGNITED here" : "battle ended here");
            }
        } else {
            watched = 0;
            was_live = false;
        }
    }

    // WATCH THE FIGHT TRIGGER, on both sides.
    //
    // Raid::Update (rva 0x60FFA0) starts a fight when Raid+0x440 is set: it
    // drains the encounter queue at Raid+0x218 (records of 0x5A8 bytes, vector
    // begin/end at +0x220/+0x228), tags the raid "battle", and clears the flag.
    // The guest's rooms were shown to hold the same content as the host's, so
    // the question left is which half of this the guest never gets -- the queued
    // encounter, or the flag. One line per change answers it.
    if (CurrentGameState() == 8) {
        static int last_flag = -1;
        static long long last_queue = -1;
        const uintptr_t raid = RaidObject();
        if (raid) {
            unsigned char flag = 0;
            uintptr_t qb = 0, qe = 0;
            SafeCopy(raid + kRaid_WalkFlag, &flag, sizeof(flag));
            SafeCopy(raid + kRaid_InventoryBegin, &qb, sizeof(qb));
            SafeCopy(raid + kRaid_InventoryEnd, &qe, sizeof(qe));
            const long long queue = (qb && qe >= qb) ? static_cast<long long>((qe - qb) / 0x5A8) : 0;
            if (flag != last_flag || queue != last_queue) {
                char nm[16] = {};
                AreaName(CurrentArea(), nm, sizeof(nm));
                Logf("FIGHT TRIGGER (%s): Raid+0x440=%u  encounter queue=%lld  in \"%s\"  battle live=%d",
                     CurrentRole() == Role::Host ? "host" : "guest", flag, queue,
                     nm[0] ? nm : "?", BattleIsLive() ? 1 : 0);
                last_flag = flag;
                last_queue = queue;
            }
        }
    }

    // HOST: report where along the current area the party stands.
    //
    // Room fights trigger on entry, which the area move already covers. Corridor
    // fights trigger at a POINT along the corridor, and the guest -- moved only
    // room to room -- stood at the corridor's start while the host walked into
    // the fight. Raid+0x294 is the party's position there (the raid saver turns
    // it into "areatile"). Sent on a meaningful change, at most ~30 times a
    // second (it was 8, which is what made the guest's party hop along), and when
    // a guest arrives; the last value before a fight is the one that matters.
    if (CurrentRole() == Role::Host && NetPeerConnected() && CurrentGameState() == 8 &&
        !BattleIsLive()) {
        static float last_pos = -1e9f;
        static uintptr_t last_area = 0;
        static DWORD last_sent = 0;
        const uintptr_t raid = RaidObject();
        const uintptr_t here = CurrentArea();
        float pos = 0.0f;
        float torch = 0.0f;
        static float last_torch = -1.0f;
        const DWORD now = GetTickCount();
        if (raid) SafeCopy(raid + kRaid_Torch, &torch, sizeof(torch));
        // The heroes' x too: a rank swap tweens them and entering a room places
        // them while the party position itself may not change at all, and a
        // standing host used to send nothing (2026-09-13: the guest's heroes were
        // left 2200 px away and missing in the next room).
        uintptr_t heroes[4] = {};
        float hx[4] = {};
        float hv[4] = {};
        static float last_hx[4] = {};
        static float last_hv[4] = {};
        const int hn = raid ? PartyHeroes(raid, heroes, 4) : 0;
        bool heroes_moved = false;
        for (int i = 0; i < hn; ++i) {
            SafeCopy(heroes[i] + kHero_DrawX, &hx[i], sizeof(float));
            SafeCopy(heroes[i] + kHero_VelX, &hv[i], sizeof(float));
            // A hero coming to rest counts even if it barely moved: the guest
            // keeps walking toward "where the host was heading" until told.
            if (fabsf(hx[i] - last_hx[i]) > 0.25f || fabsf(hv[i] - last_hv[i]) > 1.0f ||
                (hv[i] == 0.0f) != (last_hv[i] == 0.0f)) {
                heroes_moved = true;
            }
        }
        const DWORD since = now - last_sent;
        if (raid && here && SafeCopy(raid + kRaid_PartyPos, &pos, sizeof(pos)) &&
            (here != last_area || fabsf(torch - last_torch) > 0.01f || guest_arrived ||
             ((fabsf(pos - last_pos) > 0.05f || heroes_moved) && since >= 33))) {
            const int idx = IndexOfArea(here);
            if (idx >= 0) {
                SendPartyPos(idx, pos, torch, hx, hv, hn);
                for (int i = 0; i < 4; ++i) { last_hx[i] = hx[i]; last_hv[i] = hv[i]; }
                last_pos = pos;
                last_torch = torch;
                last_area = here;
                last_sent = now;
            }
        }
    }

    if (CurrentRole() != Role::Host || !NetPeerConnected()) return;
    // Only inside a raid. In town there are no areas, and reading the raid
    // object then would be reading a dead structure.
    if (CurrentGameState() != 8) return;

    const uintptr_t area = CurrentArea();
    if (!area) return;
    char name[16] = {};
    if (!AreaName(area, name, sizeof(name))) return;
    // Unchanged -- but said again when a guest arrives, because an announcement
    // made while it was still loading (or in a fight) was not acted on. Applying
    // it again is a no-op on a guest that is already there.
    const bool same = strcmp(name, g_last_sent) == 0;
    if (same && !guest_arrived) return;
    SendTilesOf(area, name, IndexOfArea(area));
    if (same) {
        SendAreaMove(name, IndexOfArea(area));
        return;
    }

    const int index = IndexOfArea(area);
    strncpy_s(g_last_sent, sizeof(g_last_sent), name, _TRUNCATE);
    ++g_sent;
    if (g_sent <= 8) {
        Logf("movement: host is in \"%s\" (index %d) -- telling the guest", name,
             index);
    }
    SendAreaMove(name, index);
}

namespace {
bool g_pos_pending = false;
bool g_pos_have = false;   // a position has arrived at all (g_pos_index means something)
int g_pos_index = -1;
float g_pos_value = 0.0f;
unsigned long g_pos_applied = 0;
bool g_torch_pending = false;
float g_torch_value = 0.0f;
float g_hero_x[4] = {};
float g_hero_vx[4] = {};
int g_hero_n = 0;
LARGE_INTEGER g_hero_at = {};   // when that sample arrived

// THE GUEST'S HEROES WALK (2026-10-09, protocol 40).
//
// They used to be STOOD at each position the host reported, eight times a second:
// no walk animation and a visible hop every 120 ms. Now each hero is steered
// toward the host's copy of itself by the engine's own follow step, every frame,
// just before the engine moves it -- so it accelerates, walks and stops the way a
// hero trailing its leader does, and the figure animates because its mover has a
// velocity. The host's position still wins: a hero left standing a few pixels off
// is put exactly on the host's x, and one that is far off (a new area, a missed
// second) is placed there at once, as before.
using ActorMoveFn = void (*)(uintptr_t actor, float dt);
using SeekFn = bool (*)(float* mover, float* target, float* lead_vel, float stop);
ActorMoveFn g_actor_move_orig = nullptr;
SeekFn g_seek = nullptr;
bool g_walk_hooked = false;

// The engine lets a follower stop within 15 of its spot; the guest's heroes then
// get put on the host's exact x, so the gap is kept below what the eye catches.
constexpr float kWalkStopPx = 3.0f;
// Further off than this is not a walk, it is a different place.
constexpr float kWalkPlacePx = 150.0f;
// How far ahead of a report the host's hero is assumed to have walked on.
constexpr float kWalkLeadSeconds = 0.066f;

// Which actors to steer this frame; built before the engine's update, used inside it.
uintptr_t g_guide_hero[4] = {};
int g_guide_n = 0;

// What the walk looked like, for one line a second in the verbose log.
float g_trace_prev_x = 0.0f;
float g_trace_step = 0.0f;
float g_trace_gap = 0.0f;
unsigned g_trace_frames = 0;
unsigned long g_placed = 0;

// DEVELOPER TEST ONLY: [diag] test_walk_speed=N gives every hero a top walking speed
// of N on this machine (what the "Faster Walking" mods do through the rules
// files: 550-600 against the game's own lower figure); [diag] test_walk_old=1
// switches the keep-pace step below off, to see the fault it cures.
int g_test_walk_speed = -1;
int g_test_walk_old = 0;

float SampleAgeSeconds() {
    LARGE_INTEGER now{}, freq{};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    if (!freq.QuadPart || !g_hero_at.QuadPart) return 0.0f;
    return static_cast<float>(static_cast<double>(now.QuadPart - g_hero_at.QuadPart) /
                              static_cast<double>(freq.QuadPart));
}

// Stand a hero at x with no motion left in it -- what the encounter starter (rva
// 0x7707D0) does to every hero before it lines a party up.
void PlaceHero(uintptr_t h, float x) {
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    uint64_t zero8 = 0;
    uint32_t zero4 = 0;
    SafeCopy(base + kGlobal_NoTarget, &zero8, sizeof(zero8));
    SafeCopy(base + kGlobal_NoTarget3, &zero4, sizeof(zero4));
    *reinterpret_cast<volatile float*>(h + kHero_DrawX) = x;
    *reinterpret_cast<volatile float*>(h + kHero_PosX) = x;
    *reinterpret_cast<volatile uint64_t*>(h + kHero_VelX) = zero8;
    *reinterpret_cast<volatile uint32_t*>(h + kHero_VelX + 8) = zero4;
    *reinterpret_cast<volatile uint64_t*>(h + kHero_Force) = zero8;
    *reinterpret_cast<volatile uint32_t*>(h + kHero_Force + 8) = zero4;
    *reinterpret_cast<volatile uint8_t*>(h + kHero_KeepFacing) = 0;
    *reinterpret_cast<volatile uint32_t*>(h + kHero_MoveMode) = 0;
}

void GuideHero(uintptr_t h, int i) {
    __try {
        float* mover = reinterpret_cast<float*>(h + kHero_PosX);
        // The drawn x is the one the update is about to copy into the mover.
        const float x = *reinterpret_cast<float*>(h + kHero_DrawX);
        const float tx = g_hero_x[i];
        const float age = SampleAgeSeconds();
        // A report that says "walking" and is never followed by another is stale:
        // the host stopped, or went into a fight and stopped reporting.
        const float tvx = age > 0.4f ? 0.0f : g_hero_vx[i];
        const float gap = tx - x;

        if (i == 0) {
            if (g_trace_frames && fabsf(x - g_trace_prev_x) > g_trace_step) {
                g_trace_step = fabsf(x - g_trace_prev_x);
            }
            if (fabsf(gap) > g_trace_gap) g_trace_gap = fabsf(gap);
            g_trace_prev_x = x;
            ++g_trace_frames;
        }

        if (fabsf(gap) > kWalkPlacePx) {
            PlaceHero(h, tx);
            // Placed, and still walking if the host's hero is: standing it there
            // with no speed made it fall behind again at once (see below).
            if (tvx != 0.0f && !g_test_walk_old) mover[6] = tvx;
            if (i == 0) {
                ++g_placed;
                if (g_placed <= 5 || g_placed % 50 == 0) {
                    Logf("movement: heroes placed where the host's stand (lead hero was "
                         "%.0f away, #%lu)", gap, g_placed);
                }
            }
            return;
        }
        // The follower loop's own preparation (rva 0x7657A0): plain steering, no
        // "walk to a spot" of the engine's left running. The force is cleared as
        // well, because that loop has already pushed heroes 2-4 toward THIS side's
        // leader this frame -- a hero standing on the host's x would be nudged off
        // it again, and the step below leaves a force alone inside its stop distance.
        *reinterpret_cast<volatile uint32_t*>(h + kHero_MoveMode) = 0;
        *reinterpret_cast<volatile uint8_t*>(h + kHero_KeepFacing) = 0;
        mover[9] = mover[10] = mover[11] = 0.0f;
        // KEEP THE HOST'S PACE. The follow step speeds a hero up the way the engine
        // does, by a push -- and with the "Faster Walking" mods (top speed 550-600)
        // the host's party is 150 px ahead before the push has got this one up to
        // speed. That is the "different place" limit above: the hero was placed,
        // stood still, fell behind again, 0.7 s at a time -- a party that lurched
        // forward in jumps (hand test 2026-10-10: "placed ... 150 away" five times
        // in three seconds). A hero behind the host's, and slower, takes the host's
        // speed at once; the follow step then only has the last few pixels to do.
        if (!g_test_walk_old && tvx != 0.0f && gap * tvx > 0.0f && fabsf(mover[6]) < fabsf(tvx)) {
            mover[6] = tvx;
        }
        if (tvx == 0.0f && mover[6] == 0.0f && fabsf(gap) <= kWalkStopPx + 1.0f) {
            if (gap != 0.0f) PlaceHero(h, tx);   // at rest beside the spot: onto it
            return;
        }
        float target[3] = {tx + tvx * (age < kWalkLeadSeconds ? age : kWalkLeadSeconds),
                           mover[1], mover[2]};
        float lead[3] = {tvx, 0.0f, 0.0f};
        g_seek(mover, target, lead, kWalkStopPx);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_guide_n = 0;
    }
}

void ActorMoveDetour(uintptr_t actor, float dt) {
    if (g_test_walk_speed < 0) {
            char ini[MAX_PATH] = {};
            GetModuleFileNameA(nullptr, ini, sizeof(ini));
            char* slash = strrchr(ini, '\\');
            if (slash) slash[1] = 0;
            strcat_s(ini, "ddcoop.ini");
        g_test_walk_speed = static_cast<int>(DdcIniInt("diag", "test_walk_speed", 0, ini));
        g_test_walk_old = static_cast<int>(DdcIniInt("diag", "test_walk_old", 0, ini));
        if (g_test_walk_speed > 0) {
            Logf("movement: DEVELOPER TEST -- every hero's top walking speed is %d here%s",
                 g_test_walk_speed, g_test_walk_old ? ", and the keep-pace step is OFF" : "");
        }
    }
    if (g_test_walk_speed > 0 && CurrentGameState() == 8 && !BattleIsLive() &&
        !IsBadWritePtr(reinterpret_cast<void*>(actor + kActor_WalkSpeed), 4)) {
        const uintptr_t raid = RaidObject();
        uintptr_t heroes[4] = {};
        const int hn = raid ? PartyHeroes(raid, heroes, 4) : 0;
        for (int i = 0; i < hn; ++i) {
            if (heroes[i] == actor) {
                *reinterpret_cast<volatile float*>(actor + kActor_WalkSpeed) =
                    static_cast<float>(g_test_walk_speed);
            }
        }
    }
    for (int i = 0; i < g_guide_n; ++i) {
        if (g_guide_hero[i] == actor) {
            GuideHero(actor, i);
            break;
        }
    }
    g_actor_move_orig(actor, dt);
}
}  // namespace

void InstallWalkGuide() {
    // mov [rsp+8],rbx / push rdi / sub rsp,20h / movss xmm4,[rcx+48h] / mov rbx,rcx
    static const unsigned char kMovePrologue[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48,
                                                  0x83, 0xEC, 0x20, 0xF3, 0x0F, 0x10, 0x61,
                                                  0x48, 0x48, 0x8B, 0xD9};
    static const unsigned char kSeekPrologue[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08,
                                                  0x57, 0x48, 0x81, 0xEC, 0x90, 0x00, 0x00,
                                                  0x00, 0xF3, 0x41, 0x0F, 0x10, 0x60, 0x04};
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    void* move = reinterpret_cast<void*>(base + kActorUpdateMovement);
    void* seek = reinterpret_cast<void*>(base + kMoverSeek);
    if (IsBadReadPtr(move, sizeof(kMovePrologue)) || IsBadReadPtr(seek, sizeof(kSeekPrologue)) ||
        memcmp(move, kMovePrologue, sizeof(kMovePrologue)) != 0 ||
        memcmp(seek, kSeekPrologue, sizeof(kSeekPrologue)) != 0) {
        Logf("movement: the hero walking code is not where this build expects it -- a "
             "guest's party will be moved in steps instead of walking");
        return;
    }
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) return;
    void* orig = nullptr;
    if (MH_CreateHook(move, reinterpret_cast<void*>(&ActorMoveDetour), &orig) != MH_OK ||
        MH_EnableHook(move) != MH_OK) {
        Logf("movement: could not hook the hero walking code -- a guest's party will be "
             "moved in steps instead of walking");
        return;
    }
    g_actor_move_orig = reinterpret_cast<ActorMoveFn>(orig);
    g_seek = reinterpret_cast<SeekFn>(seek);
    g_walk_hooked = true;
    Logf("movement: a guest's heroes walk along with the host's (rva 0x%llX and 0x%llX, "
         "prologues verified)",
         static_cast<unsigned long long>(kActorUpdateMovement),
         static_cast<unsigned long long>(kMoverSeek));
}

// Guest, once a frame BEFORE the engine's update: which heroes to steer in it.
void PrepareWalkGuide() {
    g_guide_n = 0;
    if (!g_walk_hooked || CurrentRole() != Role::Guest || !NetPeerConnected()) return;

    // One line a second while the party is moving, so a run can be read afterwards.
    static DWORD last_line = 0;
    const DWORD now = GetTickCount();
    if (now - last_line >= 1000) {
        last_line = now;
        if (g_trace_frames && g_trace_step > 0.05f) {
            LogV("movement: walking with the host -- lead hero at x %.0f, at most %.0f "
                 "behind, largest move in one frame %.1f (%u frames)",
                 g_trace_prev_x, g_trace_gap, g_trace_step, g_trace_frames);
        }
        g_trace_frames = 0;
        g_trace_step = 0.0f;
        g_trace_gap = 0.0f;
    }

    if (!g_hero_n || !g_pos_have) return;
    if (CurrentGameState() != 8 || BattleIsLive() || PeerInBattle()) return;
    const uintptr_t here = CurrentArea();
    if (!here || here != AreaAtIndex(g_pos_index)) return;
    // Not while this side's own rank-swap tween is still playing: it heads for
    // the same place, and fighting it frame by frame only makes them jitter.
    if (g_tween_playing) return;
    const uintptr_t raid = RaidObject();
    if (!raid) return;
    uintptr_t heroes[4] = {};
    const int hn = PartyHeroes(raid, heroes, 4);
    for (int i = 0; i < hn && i < g_hero_n; ++i) {
        if (IsBadWritePtr(reinterpret_cast<void*>(heroes[i] + kHero_DrawX), 4) ||
            IsBadWritePtr(reinterpret_cast<void*>(heroes[i] + kHero_PosX), 0x60)) {
            break;
        }
        g_guide_hero[g_guide_n++] = heroes[i];
    }
}

void OnPeerHeroX(const float* xs, const float* vxs, int n) {
    if (CurrentRole() != Role::Guest) return;
    g_hero_n = n;
    for (int i = 0; i < n; ++i) {
        g_hero_x[i] = xs[i];
        g_hero_vx[i] = vxs[i];
    }
    QueryPerformanceCounter(&g_hero_at);
}

void OnPeerPartyPos(int index, float pos, float torch) {
    if (CurrentRole() != Role::Guest) return;
    g_torch_value = torch;
    g_torch_pending = true;
    g_pos_index = index;
    g_pos_value = pos;
    g_pos_pending = true;
    g_pos_have = true;
}

// THE LIGHT GOES THROUGH THE ENGINE'S OWN TORCH CHANGE, not a float write.
//
// FUN_140606990(Raid, delta, flag) clamps, writes Raid+0x5F14, and then runs
// Actor::UpdateBuffsInternal on every hero -- which is what re-evaluates the
// light-dependent buffs (QUIRK_lightabove / lightbelow damage and the like).
// Writing the float alone left the guest's heroes on the buffs of the light it
// had drained to by itself: a room fight began at 74 on the guest and 80 on the
// host, and with identical dice Dismas's riposte rolled 4-8 on the host and 4-7
// on the guest; a Plague Grenade killed on one machine only, and the fight
// parted (2026-09-13, app.log draw diff).

bool SetTorchLikeEngine(float value, float* before) {
    const uintptr_t r = RaidObject();
    if (!r) return false;
    float mine = 0.0f;
    if (!SafeCopy(r + kRaid_Torch, &mine, sizeof(mine))) return false;
    if (before) *before = mine;
    if (mine == value) return true;
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    __try {
        reinterpret_cast<void (*)(uintptr_t, float, uint8_t)>(base + kModifyTorch)(r, value - mine,
                                                                                  0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

float LeadHeroX() {
    uintptr_t hero = 0;
    float x = 0.0f;
    if (PartyHeroes(RaidObject(), &hero, 1)) SafeCopy(hero + kHero_DrawX, &x, sizeof(x));
    return x;
}

// Stand a hero figure at x with no walk left in it, as the encounter starter
// (rva 0x7707D0) does before it lines a party up: position AND drawn position, and
// the velocity / force / facing / move mode cleared to the engine's own "none"
// values. Position alone does not stick -- the figure walks straight back.
bool StandHeroAt(uintptr_t h, float x) {
    if (IsBadWritePtr(reinterpret_cast<void*>(h + kHero_DrawX), 4)) return false;
    if (IsBadWritePtr(reinterpret_cast<void*>(h + kHero_PosX), 0x60)) return false;
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    uint64_t sent8 = 0;
    uint32_t sent4 = 0;
    SafeCopy(base + kGlobal_NoTarget, &sent8, sizeof(sent8));
    SafeCopy(base + kGlobal_NoTarget3, &sent4, sizeof(sent4));
    *reinterpret_cast<volatile float*>(h + kHero_DrawX) = x;
    *reinterpret_cast<volatile float*>(h + kHero_PosX) = x;
    *reinterpret_cast<volatile uint64_t*>(h + kHero_VelX) = sent8;
    *reinterpret_cast<volatile uint32_t*>(h + kHero_VelX + 8) = sent4;
    *reinterpret_cast<volatile uint64_t*>(h + kHero_Force) = sent8;
    *reinterpret_cast<volatile uint32_t*>(h + kHero_Force + 8) = sent4;
    *reinterpret_cast<volatile uint8_t*>(h + kHero_KeepFacing) = 0;
    *reinterpret_cast<volatile uint32_t*>(h + kHero_MoveMode) = 0;
    return true;
}

void ApplyPendingPartyPos() {
    if (!g_enabled) return;
    // Light first, and regardless of area: it belongs to the whole party.
    if (g_torch_pending && CurrentGameState() == 8 && !BattleIsLive()) {
        float mine = 0.0f;
        if (SetTorchLikeEngine(g_torch_value, &mine)) {
            if (fabsf(mine - g_torch_value) >= 1.0f) {
                Logf("movement: torchlight %.0f -> %.0f to match the host", mine, g_torch_value);
            }
        }
        g_torch_pending = false;
    }
    if (!g_pos_pending) return;
    if (CurrentGameState() != 8 || BattleIsLive()) return;
    // Same area first. A position arriving before the area move has been
    // applied belongs to a room this side is not in yet -- keep it.
    const uintptr_t here = CurrentArea();
    if (!here || here != AreaAtIndex(g_pos_index)) return;
    const uintptr_t raid = RaidObject();
    if (!raid) return;
    const uintptr_t slot = raid + kRaid_PartyPos;
    if (IsBadWritePtr(reinterpret_cast<void*>(slot), sizeof(float))) return;
    float mine = 0.0f;
    SafeCopy(slot, &mine, sizeof(mine));
    // WHILE THE HEROES WALK, THE ENGINE KEEPS THIS ITSELF: RaidDisplay::Update sets
    // Raid+0x294 to the lead hero's x - 180 on every frame that hero is moving.
    // Writing the host's value over it each time made two writers of one float.
    // The host's value goes in once the lead hero stands where the host's does.
    if (g_guide_n > 0) {
        float x = 0.0f, vx = 0.0f;
        SafeCopy(g_guide_hero[0] + kHero_DrawX, &x, sizeof(x));
        SafeCopy(g_guide_hero[0] + kHero_VelX, &vx, sizeof(vx));
        if (vx != 0.0f || fabsf(g_hero_x[0] - x) > kWalkStopPx + 1.0f) return;
    }
    if (mine != g_pos_value) *reinterpret_cast<volatile float*>(slot) = g_pos_value;
    // Without the walk guide (its hook refused): stand the figures there, as before.
    if (!g_walk_hooked) {
        uintptr_t heroes[4] = {};
        const int hn = PartyHeroes(raid, heroes, 4);
        // Position alone does not stick: each hero walks toward a target, and a
        // figure moved without clearing it walked straight back (the guest's
        // heroes sat at 1260 while 100+ position updates were applied). Clear
        // the targets exactly as the encounter starter (rva 0x7707D0) does
        // before it lines a party up.
        float before = 0.0f, target = 0.0f;
        if (hn) {
            SafeCopy(heroes[0] + kHero_PosX, &before, sizeof(before));
            SafeCopy(heroes[0] + kActor_WalkTarget, &target, sizeof(target));
        }
        // Not while this side's own rank-swap tween is still playing: it heads for
        // the same place, and fighting it frame by frame only makes them jitter.
        const bool tweening = g_tween_playing;
        for (int i = 0; i < hn && i < g_hero_n && !tweening; ++i) {
            StandHeroAt(heroes[i], g_hero_x[i]);
        }
        if (hn && g_hero_n && (g_pos_applied <= 5 || g_pos_applied % 50 == 0)) {
            Logf("movement: lead hero x %.1f -> %.1f (its walk target was %.1f)",
                 before, g_hero_x[0], target);
        }
    }
    g_pos_pending = false;
    ++g_pos_applied;
    if (g_pos_applied <= 5 || g_pos_applied % 50 == 0) {
        Logf("movement: party position %.2f -> %.2f to match the host (#%lu)",
             mine, g_pos_value, g_pos_applied);
    }
}

bool AreaMoveOnItsWay() { return g_pending; }

void OnPeerAreaTiles(const AreaTilesMsg& m) {
    if (CurrentRole() != Role::Guest) return;
    g_tiles = m;
    if (g_tiles.count < 0 || g_tiles.count > kMaxAreaTiles) g_tiles.count = 0;
}

void OnPeerAreaMove(const char* name, int index) {
    if (!g_enabled) return;
    if (CurrentRole() != Role::Guest) return;
    if (!name || !name[0]) return;

    // Not while fighting. A battle is built from the room the party is standing
    // in; moving the party out from under a live battle would be replacing the
    // ground during the fight. The host cannot change area mid-battle either, so
    // this only guards against a message arriving late.
    if (BattleIsLive()) {
        // Once per area: the host now re-announces every 3 s, so logging each
        // refusal buried the battle log under identical lines.
        static char said[16] = {};
        if (strcmp(said, name) != 0) {
            strncpy_s(said, sizeof(said), name, _TRUNCATE);
            Logf("movement: ignoring moves to \"%s\" while a battle is live here", name);
        }
        return;
    }
    if (CurrentGameState() != 8) return;
    // THE FARMSTEAD'S TELEPORTS are this game's own engine's to make, from the
    // host's dice (wave_sync.cpp). Moving the party as well put it in the new area
    // twice over, and before the wave it was to fight there had been rolled.
    if (WaveMoveIsOurs()) return;

    char here[16] = {};
    if (AreaName(CurrentArea(), here, sizeof(here)) && strcmp(here, name) == 0) {
        return;                                       // already there
    }

    strncpy_s(g_pending_name, sizeof(g_pending_name), name, _TRUNCATE);
    g_pending_index = index;
    g_pending = true;
}

// A CORRIDOR STARTS AT THE ROOM THE PARTY LEAVES -- on the guest as on the host.
//
// The engine keeps a corridor's tiles in walking order. Its travel request (what a map click or the
// stick calls) turns the tile array round when the corridor is entered from its far end: if tile[0]
// connects to the DESTINATION room, tiles i and n-1-i are swapped (each place keeping its own +0x3C
// position), and Area+0x188 "reversed" is toggled. The guest is moved by Raid::MoveToArea alone,
// which does none of that: left so, a corridor the host walks "backwards" is MIRRORED here, and its
// fights, curios, traps and obstacles are at the wrong end.
//
// Done here the way the engine does it, before the move, with the engine's own tile copy and
// assign. Only from a room into a corridor that ends at that room.
constexpr size_t kTileBytes = 200;

void TurnCorridorLikeTheEngine(uintptr_t from, uintptr_t corridor) {
    int from_type = -1, to_type = -1;
    if (!from || !corridor || from == corridor) return;
    if (!SafeCopy(from + kArea_Kind, &from_type, 4) || from_type != 0) return;       // a room
    if (!SafeCopy(corridor + kArea_Kind, &to_type, 4) || to_type != 1) return;       // a corridor
    uintptr_t b = 0, e = 0;
    if (!SafeCopy(corridor, &b, 8) || !SafeCopy(corridor + 8, &e, 8)) return;
    if (!b || e <= b || (e - b) % kTileBytes != 0) return;
    const int n = static_cast<int>((e - b) / kTileBytes);
    if (n < 2 || n > 40) return;
    int room = 0, first = 0, last = 0;
    SafeCopy(from + kArea_Index, &room, 4);
    SafeCopy(b + kTile_RoomId, &first, 4);
    SafeCopy(b + static_cast<size_t>(n - 1) * kTileBytes + kTile_RoomId, &last, 4);
    if (!room || first == room || last != room) return;    // already starts here, or not its corridor

    static const unsigned char kCopyPrologue[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x4C,
                                                  0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48};
    static const unsigned char kAssignPrologue[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83,
                                                    0xEC, 0x20, 0x8B, 0x02, 0x48, 0x8B, 0xDA, 0x89};
    static const unsigned char kReleasePrologue[] = {0x4C, 0x8B, 0xC9, 0x4C, 0x8B, 0xD2, 0x8B, 0x0A,
                                                     0x85, 0xC9, 0x0F, 0x88, 0x83, 0x00, 0x00, 0x00};
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    char nm[16] = {}, rn[16] = {};
    AreaName(corridor, nm, sizeof(nm));
    AreaName(from, rn, sizeof(rn));
    if (IsBadReadPtr(reinterpret_cast<void*>(base + kTileCopy), 16) ||
        memcmp(reinterpret_cast<void*>(base + kTileCopy), kCopyPrologue, 16) != 0 ||
        memcmp(reinterpret_cast<void*>(base + kTileAssign), kAssignPrologue, 16) != 0 ||
        memcmp(reinterpret_cast<void*>(base + kHandleRelease), kReleasePrologue, 16) != 0) {
        Logf("movement: corridor \"%s\" is the other way round here than on the host, and the "
             "game's code for turning it is not where this build expects it -- left as it is",
             nm);
        return;
    }
    using CopyFn = void* (*)(void* dst, const void* src);
    using AssignFn = void* (*)(void* dst, const void* src);
    using ReleaseFn = void (*)(void* mgr, void* handle);
    const auto copy = reinterpret_cast<CopyFn>(base + kTileCopy);
    const auto assign = reinterpret_cast<AssignFn>(base + kTileAssign);
    const auto release = reinterpret_cast<ReleaseFn>(base + kHandleRelease);
    bool ok = true;
    __try {
        for (int i = 0; i < n / 2; ++i) {
            const uintptr_t a = b + static_cast<size_t>(i) * kTileBytes;
            const uintptr_t z = b + static_cast<size_t>(n - 1 - i) * kTileBytes;
            const uint64_t keep_a = *reinterpret_cast<uint64_t*>(a + kTile_MapPos);
            const uint64_t keep_z = *reinterpret_cast<uint64_t*>(z + kTile_MapPos);
            alignas(16) unsigned char tmp[kTileBytes];
            memset(tmp, 0, sizeof(tmp));
            copy(tmp, reinterpret_cast<void*>(a));
            assign(reinterpret_cast<void*>(a), reinterpret_cast<void*>(z));
            assign(reinterpret_cast<void*>(z), tmp);
            *reinterpret_cast<uint64_t*>(a + kTile_MapPos) = keep_a;
            *reinterpret_cast<uint64_t*>(z + kTile_MapPos) = keep_z;
            int h0 = 0, h1 = 0;
            memcpy(&h0, tmp + kTile_Handle, 4);
            memcpy(&h1, tmp + kTile_Handle2, 4);
            if (h0 >= 0 && h1 >= 0) {
                void* mgr = *reinterpret_cast<void**>(base + kGlobal_HandleMgr);
                if (mgr) release(mgr, tmp + kTile_Handle);
            }
        }
        unsigned char* reversed = reinterpret_cast<unsigned char*>(corridor + kArea_Reversed);
        *reversed = *reversed ? 0 : 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    Logf("movement: corridor \"%s\" %s (%d tiles)", nm,
         ok ? "turned to start at the room the party leaves, as the host's does"
            : "could NOT be turned round -- its contents may be mirrored here", n);
    (void)rn;
}

// A GUEST'S OWN RETREAT WALK-OUT MUST FINISH FIRST. After the host's
// retreat, the guest's engine ends the fight and walks the party back out of the
// room, as the host's does. The host's "now in coOP" arrived in the same frames and
// was applied on top: the party entered coOP twice, the dungeon screen kept the
// fight's creatures in its list after they were freed, and on the NEXT retreat from
// that room every guest crashed reading them (Darkest+0x731D87 / +0x607A72, four
// hand tests in a row, always the second retreat). So a move waits until this
// game's own walk-out has ended -- its area changed, or the screen is back to
// exploring after it left it -- and a move into the area the party is already in
// is never made.
bool g_retreat_hold = false;
uintptr_t g_retreat_area = 0;
bool g_retreat_left_exploring = false;

int DisplayState() {
    const uintptr_t rd = RaidDisplayPtr();
    int st = -1;
    if (rd) SafeCopy(rd + kDisplay_State, &st, sizeof(st));    // tile_fight.cpp kRaidDisplay_State
    return st;
}

bool RetreatWalkOutDone() {
    if (!g_retreat_hold) return true;
    const uintptr_t now = CurrentArea();
    const int st = DisplayState();
    if (st != 2) g_retreat_left_exploring = true;
    if ((now && now != g_retreat_area) || (g_retreat_left_exploring && st == 2 && !BattleIsLive())) {
        g_retreat_hold = false;
        char nm[16] = {};
        AreaName(now, nm, sizeof(nm));
        Logf("movement: this game's own retreat walk-out is over (now in \"%s\") -- following "
             "the host again", nm[0] ? nm : "?");
        return true;
    }
    return false;
}

void ApplyPendingMove() {
    if (!g_pending) return;
    if (!RetreatWalkOutDone()) return;             // kept: applied once the walk-out ends
    g_pending = false;

    // RESOLVE BY INDEX, VERIFY BY NAME.
    //
    // Either alone is a silent failure waiting to happen: an index means nothing
    // if the two sides built their vectors differently, and a name may not exist
    // at all in a procedurally generated dungeon. Requiring both to agree turns
    // either kind of drift into a refusal instead of a party teleported into the
    // wrong room.
    const uintptr_t target = AreaAtIndex(g_pending_index);
    if (!target) {
        Logf("movement: REFUSING -- no area at index %d for \"%s\"", g_pending_index,
             g_pending_name);
        return;
    }
    if (target == CurrentArea()) {
        Logf("movement: the party is already in \"%s\" -- nothing to move", g_pending_name);
        TakeHostTiles(target);
        return;
    }
    char got[16] = {};
    if (!AreaName(target, got, sizeof(got)) || strcmp(got, g_pending_name) != 0) {
        Logf("movement: REFUSING -- index %d here is \"%s\" but the host called it "
             "\"%s\". The two maps do not agree, and moving on a guess would put "
             "the party in the wrong room",
             g_pending_index, got[0] ? got : "?", g_pending_name);
        return;
    }

    const uintptr_t raid = RaidObject();
    if (!raid) return;
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    using MoveFn = void (*)(uintptr_t raid, uintptr_t area);
    using ResolveFn = uintptr_t (*)(uintptr_t first);
    using PrepareFn = void (*)(uintptr_t what, char flag);
    const auto move = reinterpret_cast<MoveFn>(base + off::kRaid_MoveToArea);
    const auto resolve = reinterpret_cast<ResolveFn>(base + off::kArea_PrepareResolve);
    const auto prepare = reinterpret_cast<PrepareFn>(base + off::kArea_Prepare);

    ++g_applied;
    if (g_applied <= 8) {
        Logf("movement: following the host into \"%s\" (index %d)", g_pending_name,
             g_pending_index);
    }
    __try {
        // THE PREPARATION CALL IS GONE, on evidence.
        //
        // Both UI move paths call Resolve(*(void**)area) then Prepare(x, 0)
        // before moving, so it looked like the step a driven move was missing --
        // the guest kept arriving in rooms that held nothing. It was not. With
        // the call in place every room still reported "0 content item(s)", so it
        // buys nothing, and it coincided with a new failure: the guest snagging
        // on a Thorny Thicket the host had already cleared, which had never
        // happened while following before.
        //
        // A call that demonstrably does not help and plausibly hurts does not
        // stay on a hunch. What actually fills a room is still unknown.
        (void)resolve;
        (void)prepare;

        // Before the move, as the engine's own travel request does.
        TurnCorridorLikeTheEngine(CurrentArea(), target);
        TakeHostTiles(target);

        // "WHERE THE PARTY CAME FROM" -- the write the driven move was missing.
        // Both engine travel paths set Raid+0x55D8 to the index of
        // the area being left, right before Raid_MoveToArea; the retreat walks the
        // party out to that area. Without it a guest kept the area from one move
        // earlier: after a retreat its engine walked to rooO while the host's
        // walked to coOP, and the SECOND retreat from that room crashed every guest
        // (Darkest+0x607A72, the dungeon view's stale prop list; 11-10 and today).
        const uintptr_t leaving = CurrentArea();
        int32_t leaving_index = 0;
        if (leaving && SafeCopy(leaving + off::kArea_Index, &leaving_index, sizeof(leaving_index)) &&
            !IsBadWritePtr(reinterpret_cast<void*>(raid + off::kRaid_CameFromIndex), 4)) {
            *reinterpret_cast<volatile int32_t*>(raid + off::kRaid_CameFromIndex) = leaving_index;
        }

        move(raid, target);

        // The party's tile coordinates within the area, copied from the target
        // the way the UI does. Without these the party is in the right room at
        // the wrong place, which matters for where a fight forms up.
        int32_t a = 0, b = 0, c = 0, d = 0;
        SafeCopy(target + kArea_DoorSlots, &a, sizeof(a));   // area[5] low half
        SafeCopy(target + kArea_Field2C, &b, sizeof(b));
        SafeCopy(target + kArea_Field30, &c, sizeof(c));   // area[6] low half
        SafeCopy(target + kArea_Field34, &d, sizeof(d));
        const uintptr_t coords = raid + off::kRaid_PartyTileX;
        if (!IsBadWritePtr(reinterpret_cast<void*>(coords), 16)) {
            *reinterpret_cast<volatile int32_t*>(coords + 0) = a;
            *reinterpret_cast<volatile int32_t*>(coords + 4) = b;
            *reinterpret_cast<volatile int32_t*>(coords + 8) = c;
            *reinterpret_cast<volatile int32_t*>(coords + 12) = d;
        }
        const uintptr_t flag = raid + off::kRaid_PartyTileFlag;
        if (!IsBadWritePtr(reinterpret_cast<void*>(flag), 1)) {
            *reinterpret_cast<volatile unsigned char*>(flag) = 1;
        }

        // THE ARRIVAL STEP, which the driven move was missing.
        //
        // Both UI handlers finish a move with this, and it is the only part of
        // arrival not replicated. It is worth trying precisely because the map
        // is empty at raid start on BOTH machines -- 0 of 13 areas holding
        // anything on each, measured -- so rooms are filled by arriving, and
        // this is what arriving does after the party has been placed.
        uintptr_t arrival = 0;
        if (SafeCopy(raid + off::kRaid_ArrivalHook, &arrival, sizeof(arrival)) &&
            arrival) {
            using ArrivedFn = void (*)(uintptr_t what);
            const auto arrived = reinterpret_cast<ArrivedFn>(base + off::kRaid_OnArrived);
            arrived(arrival);
        }

        unsigned int count = 0;
        SafeCopy(target + kArea_ContentCount, &count, sizeof(count));
        if (g_applied <= 8) {
            Logf("movement: \"%s\" now holds %u content item(s)", g_pending_name,
                 count);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Logf("movement: the move sequence raised an exception going to \"%s\" -- "
             "movement sync is switching itself off rather than repeating it",
             g_pending_name);
        g_enabled = false;
    }
}

void CurrentAreaLabel(char* out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    const uintptr_t area = CurrentArea();
    if (!area) return;
    char nm[16] = {};
    if (AreaName(area, nm, sizeof(nm))) strncpy_s(out, cap, nm, _TRUNCATE);
}

void NoteRetreatFollowed() {
    g_retreat_hold = true;
    g_retreat_area = CurrentArea();
    g_retreat_left_exploring = false;
}

} // namespace ddc
