// hamlet_mirror.cpp -- see hamlet_mirror.h.

#include "hamlet_mirror.h"

#include <windows.h>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <deque>
#include <vector>

#include "dd_offsets.h"
#include "MinHook.h"
#include "controller.h"
#include "drag_watch.h"
#include "game_state.h"
#include "ini_gate.h"
#include "log.h"
#include "player_names.h"
#include "remote.h"
#include "seats.h"
#include "window_label.h"

namespace ddc {
using namespace off;   // dd_offsets.h
namespace {

constexpr int kHamlet = 19;
constexpr unsigned kSdlKeyDown = 0x300, kSdlKeyUp = 0x301, kSdlMouseMotion = 0x400,
                   kSdlMouseButtonDown = 0x401, kSdlMouseButtonUp = 0x402,
                   kSdlMouseWheel = 0x403;
constexpr unsigned char kButtonLeft = 1, kButtonRight = 3;

int Get32(const void* ev, size_t off) {
    int v = 0;
    memcpy(&v, static_cast<const char*>(ev) + off, 4);
    return v;
}

// A window position in the game's layout units x 16 (window_label.h), so it
// names the same thing on a guest whose window is another shape.
void ToLayout(int px, int py, int w, int h, int16_t* x, int16_t* y) {
    float lx = 0.0f, ly = 0.0f;
    WindowToLayout(static_cast<float>(px), static_cast<float>(py), w, h, &lx, &ly);
    auto pack = [](float v) {
        v *= 16.0f;
        if (v < -32000.0f) v = -32000.0f;
        if (v > 32000.0f) v = 32000.0f;
        return static_cast<int16_t>(v);
    };
    *x = pack(lx);
    *y = pack(ly);
}

using EmbarkFn = void (*)();
EmbarkFn g_embark_a = nullptr;
EmbarkFn g_embark_b = nullptr;

bool RefuseEmbark() {
    if (CurrentRole() != Role::Guest || !NetPeerConnected()) return false;
    static bool said = false;
    if (!said) {
        said = true;
        Logf("hamlet: this game's own embark refused -- the host embarks, and this game "
             "follows it into the dungeon");
    }
    return true;
}
void EmbarkDetourA() { if (!RefuseEmbark() && g_embark_a) g_embark_a(); }
void EmbarkDetourB() { if (!RefuseEmbark() && g_embark_b) g_embark_b(); }

// NOR A BUTCHER'S CIRCUS MATCH. The host walking into the Circus is mirrored like
// any other screen, and its "Enter the Ring" would start the game's online
// matchmaking on every guest too. TownDisplay::EnterMatch(EMatchType) 0x6D9E40 and
// ProgressOfflineRankedMatch 0x6DFE00 (RTTI lambdas) refuse on a connected guest.
using MatchFn = void (*)(uintptr_t display, uintptr_t type);
MatchFn g_enter_match = nullptr;
using OfflineFn = void (*)(uintptr_t display);
OfflineFn g_offline_match = nullptr;

bool RefuseMatch() {
    if (CurrentRole() != Role::Guest || !NetPeerConnected()) return false;
    static bool said = false;
    if (!said) {
        said = true;
        Logf("hamlet: a Butcher's Circus match refused on this guest -- only the host's game "
             "plays one");
    }
    return true;
}
void EnterMatchDetour(uintptr_t d, uintptr_t t) { if (!RefuseMatch() && g_enter_match) g_enter_match(d, t); }
void OfflineMatchDetour(uintptr_t d) { if (!RefuseMatch() && g_offline_match) g_offline_match(d); }

bool HookChecked(uintptr_t fn, const unsigned char* prologue, size_t n, void* detour, void** orig,
                 const char* what, const char* without = "a guest's own one is not refused") {
    if (memcmp(reinterpret_cast<void*>(fn), prologue, n) != 0) {
        Logf("hamlet: %s is not where this build has it -- %s", what, without);
        return false;
    }
    return MH_CreateHook(reinterpret_cast<void*>(fn), detour, orig) == MH_OK &&
           MH_EnableHook(reinterpret_cast<void*>(fn)) == MH_OK;
}

// THE ESTATE ITSELF IS CHECKED, NOT LEFT TO THE CLICKS (2026-10-23, user: "i don't
// want critical things like sync handled by unreliable functions like GUI clicks
// ... if we use gui clicks for anything, i want a more reliable function to
// accompany it").
//
// The replayed input is the live view only, and it can miss: the same click, given
// to both games, opened the Blacksmith on the guest while the host's game -- still
// fading the town in -- took it as a hover (2026-10-23, twice). What the estate IS
// comes from the engine's own saves. The game builds every save file on its main
// thread and hands it to Storage::WriteFile (0x2487E0, which makes the
// StorageWriteFileCommand -- RTTI -- that a worker thread then writes out). Hooked
// there, a file's exact bytes are seen the moment the engine decides them: no
// disk, no waiting for the worker.
//
// Each machine fingerprints the estate files it saves in the Hamlet, and the host
// sends its fingerprints. The guest pairs them in order, file by file: its n-th
// save of persist.estate.json against the host's n-th. The same actions make the
// same saves in the same order (measured 2026-10-23: a Blacksmith purchase wrote
// estate + upgrades on both, data identical). A pair that differs, or a host save
// with no partner once the guest has acted on every input sent before it (the
// action never happened here -- a missed click), means this Hamlet is no longer
// the host's: the guest asks for the host's save and reloads it, as FIX DESYNC
// does.
//
// Same data, different bytes: the field index carries an engine-internal flag (bit
// 31 of each 12-byte entry's last word) that differed between two machines writing
// identical saves. It is masked out of the fingerprint.

// int* Storage::WriteFile(Storage*, int* handle, const char* container,
//                         const char* name, const void* data, uint32 size, ...)
using WriteFileFn = int* (*)(uintptr_t, int*, const char*, const char*, const void*, uint32_t,
                             uintptr_t, uint8_t, uintptr_t);
WriteFileFn g_write_file = nullptr;

// The files that are the estate. Not persist.game.json (it carries the time), nor
// narration / journal / trackers (barks and bookkeeping, which may differ while the
// estate does not).
const char* const kEstateFiles[] = {
    "persist.estate.json",   "persist.roster.json",      "persist.town.json",
    "persist.upgrades.json", "persist.progression.json", "persist.quest.json",
};
constexpr int kEstateFileCount = sizeof(kEstateFiles) / sizeof(kEstateFiles[0]);

// How many bytes from p may be read (0: none). VirtualQuery, not IsBadReadPtr:
// that one probes by faulting, and the crash reporter wrote every probe of the
// save writer's non-string argument as a red "!!! EXCEPTION" (2026-10-23).
size_t Readable(const void* p) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!p || !VirtualQuery(p, &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return 0;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return 0;
    const uintptr_t end = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return end - reinterpret_cast<uintptr_t>(p);
}

int EstateFileIndex(const char* name) {
    size_t room = Readable(name);
    if (!room) return -1;
    const char* base = name;
    for (const char* p = name; room && *p; ++p, --room) {
        if (*p == '/' || *p == '\\') base = p + 1;
    }
    if (!room) return -1;            // no end in readable memory: not a name
    for (int i = 0; i < kEstateFileCount; ++i) {
        if (_stricmp(base, kEstateFiles[i]) == 0) return i;
    }
    return -1;
}

uint64_t Fnv(const unsigned char* p, size_t n, uint64_t hash = 1469598103934665603ULL) {
    for (size_t i = 0; i < n; ++i) hash = (hash ^ p[i]) * 1099511628211ULL;
    return hash;
}

// SAME ESTATE, DIFFERENT BYTES (2026-10-23 .. 10-25). Two games holding the same
// Hamlet write it differently, and nearly every difference comes from LOADING a
// save -- which every guest has done and the host has not:
//   - maps come back in another order: quirks alphabetical after a load, in
//     generation order before; a recruit dropped one slot over in the roster;
//   - ids and counters advance on a load: a recruit is hero 402 on the host and
//     403 on a guest; nextGuid A4 vs A7; buff_group_next_guid;
//   - values each game makes for itself: timestamp (its own clock), rng_seed
//     (redrawn on every save), current_hp (a recruit's real HP until a load, then
//     the placeholder 1 -- and heroes start every quest at full health);
//   - the bytes between a value's name and its 4-aligned value are never written,
//     and their COUNT changes when a reorder moves the field.
// So the save is not hashed as bytes but as what it says. Its own field index is
// walked: header words [5] objects and [6] where (16 bytes each: parent, field,
// direct children, all children), [11] fields and [12] where (12 bytes: name hash,
// offset in the data, info -- bit 0 an object, bits 2-10 the name's length with its
// terminator, bits 11-30 the object's index), [14] the data size and [15] where.
// Fields come in depth-first order, so an object's direct children follow it.
//   - an object's children are hashed as a SET (sorted): order never counts;
//   - children named by number (map keys: hero ids, list positions) are hashed
//     without their names;
//   - a value is its bytes from the 4-aligned start (1-byte values have none);
//   - a value holding a save of its own (a hero's raw_data) is hashed the same way;
//   - the values above are left out, and last_party_guids (ids) as a whole.
// What remains is every value that IS the estate -- gold, stress, quirks,
// trinkets, skills, buildings -- each compared exactly. A save this cannot parse
// is hashed as plain bytes, which errs toward a reload, never toward a miss.
uint32_t Get32(const unsigned char* p) {
    uint32_t v = 0;
    memcpy(&v, p, 4);
    return v;
}

bool OwnValue(const char* name, uint32_t len) {
    static const char* const kNames[] = {"rng_seed", "nextGuid", "buff_group_next_guid",
                                         "current_hp"};
    for (const char* k : kNames) {
        if (strlen(k) == len && memcmp(k, name, len) == 0) return true;
    }
    static const char kStamp[] = "timestamp";
    const uint32_t sl = sizeof(kStamp) - 1;
    return len >= sl && memcmp(name + len - sl, kStamp, sl) == 0;
}

struct SaveWalk {
    const unsigned char* data = nullptr;    // the data section
    uint32_t data_size = 0;
    const unsigned char* fields = nullptr;  // 12-byte entries
    uint32_t field_count = 0;
    const unsigned char* objects = nullptr; // 16-byte entries
    uint32_t object_count = 0;
    std::vector<uint32_t> offsets;          // sorted: where each value ends
    uint32_t next = 0;                      // the field being read
    int depth = 0;
    bool ok = true;
};

uint64_t CanonicalSave(const unsigned char* b, uint32_t n, int depth, bool* ok);

// One field (and, for an object, everything under it). Its name comes back too.
uint64_t WalkField(SaveWalk& w, const char** name_out, uint32_t* name_len) {
    if (!w.ok || w.next >= w.field_count || w.depth > 64) {
        w.ok = false;
        return 0;
    }
    const unsigned char* e = w.fields + w.next * 12;
    ++w.next;
    const uint32_t off = Get32(e + 4), info = Get32(e + 8);
    const uint32_t nl = (info >> 2) & 0x1FF;
    if (nl == 0 || off > w.data_size || nl > w.data_size - off) {
        w.ok = false;
        return 0;
    }
    const char* name = reinterpret_cast<const char*>(w.data + off);
    *name_out = name;
    *name_len = nl - 1;
    if (info & 1) {
        const uint32_t obj = (info >> 11) & 0xFFFFF;
        if (obj >= w.object_count) {
            w.ok = false;
            return 0;
        }
        const uint32_t kids = Get32(w.objects + obj * 16 + 8);
        std::vector<uint64_t> bare, named;
        bool numeric = kids > 0;
        ++w.depth;
        for (uint32_t k = 0; k < kids && w.ok; ++k) {
            const char* kn = nullptr;
            uint32_t kl = 0;
            const uint64_t h = WalkField(w, &kn, &kl);
            if (!w.ok) break;
            if (!kl || kn[0] < '0' || kn[0] > '9') numeric = false;
            bare.push_back(h);
            named.push_back(Fnv(reinterpret_cast<const unsigned char*>(kn), kl, h));
        }
        --w.depth;
        std::vector<uint64_t>& set = numeric ? bare : named;
        std::sort(set.begin(), set.end());
        uint64_t h = Fnv(reinterpret_cast<const unsigned char*>(numeric ? "{#" : "{"),
                         numeric ? 2 : 1);
        for (uint64_t x : set) h = Fnv(reinterpret_cast<const unsigned char*>(&x), sizeof(x), h);
        static const char kIds[] = "last_party_guids";
        if (nl - 1 == sizeof(kIds) - 1 && memcmp(name, kIds, nl - 1) == 0) return 0;
        return h;
    }
    const uint32_t start = off + nl;
    const auto it = std::upper_bound(w.offsets.begin(), w.offsets.end(), off);
    const uint32_t end = it == w.offsets.end() ? w.data_size : *it;
    if (end < start || end > w.data_size) {
        w.ok = false;
        return 0;
    }
    uint32_t v = start, len = end - start;
    if (len > 1) {
        const uint32_t pad = (4 - (start & 3)) & 3;
        v += pad < len ? pad : len;
        len = end - v;
    }
    if (OwnValue(name, nl - 1)) return Fnv(reinterpret_cast<const unsigned char*>(&len), 4);
    // A save inside the value (a hero's raw_data: its length, then 01 B1 00 00).
    for (uint32_t k = 0; k <= 8 && k + 64 <= len; ++k) {
        const unsigned char* p = w.data + v + k;
        if (p[0] == 0x01 && p[1] == 0xB1 && p[2] == 0 && p[3] == 0) {
            bool inner = false;
            const uint64_t h = CanonicalSave(p, len - k, w.depth + 1, &inner);
            if (inner) return h;
            break;
        }
    }
    return Fnv(w.data + v, len);
}

uint64_t CanonicalSave(const unsigned char* b, uint32_t n, int depth, bool* ok) {
    *ok = false;
    if (n < 64 || depth > 8 || b[0] != 0x01 || b[1] != 0xB1 || b[2] != 0 || b[3] != 0) return 0;
    SaveWalk w;
    w.depth = depth;
    w.object_count = Get32(b + 20);
    const uint32_t objects_at = Get32(b + 24);
    w.field_count = Get32(b + 44);
    const uint32_t fields_at = Get32(b + 48);
    w.data_size = Get32(b + 56);
    const uint32_t data_at = Get32(b + 60);
    if (objects_at > n || w.object_count > (n - objects_at) / 16) return 0;
    if (fields_at > n || w.field_count > (n - fields_at) / 12) return 0;
    if (data_at > n || w.data_size > n - data_at || !w.field_count) return 0;
    w.objects = b + objects_at;
    w.fields = b + fields_at;
    w.data = b + data_at;
    w.offsets.reserve(w.field_count);
    for (uint32_t i = 0; i < w.field_count; ++i) w.offsets.push_back(Get32(w.fields + i * 12 + 4));
    std::sort(w.offsets.begin(), w.offsets.end());
    const char* name = nullptr;
    uint32_t len = 0;
    const uint64_t h = WalkField(w, &name, &len);
    *ok = w.ok;
    return h;
}

uint64_t Fingerprint(const void* data, uint32_t size) {
    const auto* p = static_cast<const unsigned char*>(data);
    bool ok = false;
    const uint64_t h = CanonicalSave(p, size, 0, &ok);
    return ok ? h : Fnv(p, size);
}

struct Seen {
    uint64_t print;
    uint32_t size;
    unsigned seq;   // host saves: the n-th of this file since counting began;
                    // own saves: how many host inputs had arrived when it was made
};
unsigned g_inputs_received = 0;   // guest: host Hamlet inputs, ever
std::deque<Seen> g_host_saves[kEstateFileCount];   // guest: the host's, not yet paired
std::deque<Seen> g_own_saves[kEstateFileCount];    // guest: its own, not yet paired
unsigned g_host_count[kEstateFileCount] = {};      // host saves received, per file
unsigned g_marks_reached[kEstateFileCount] = {};   // ...whose inputs were all acted on
int g_epoch = 0;   // markers queued before the last reset are ignored
unsigned long g_pairs_matched = 0;
int g_reloads_without_match = 0;
bool g_reload_asked = false;
int g_last_state = -1;
bool g_parted = false;            // the screen check below: not following the host
bool g_parted_saw_save = false;   // ...and an estate save went by meanwhile
bool g_catching_up = false;       // ...and this game pressed its own Embark to catch up
                                  // (CatchUpEmbark): the save that press makes is the
                                  // one the host's made, not a change
unsigned g_press_marks = 0;       // guest: host presses / keys / wheel acted on here
unsigned g_press_at_mark[kEstateFileCount] = {}; // ...when each file's last save marker was reached

void ForgetSaves() {
    g_epoch = (g_epoch + 1) & 0xFFFF;
    for (int i = 0; i < kEstateFileCount; ++i) {
        g_host_saves[i].clear();
        g_own_saves[i].clear();
        g_host_count[i] = 0;
        g_marks_reached[i] = 0;
        g_press_at_mark[i] = g_press_marks;
    }
}

bool CheckingHere() {
    return CurrentRole() != Role::None && NetPeerConnected() && CurrentGameState() == kHamlet;
}

// A DIFFERENT HAMLET NO LONGER SENDS A GUEST TO THE MAIN MENU (2026-10-25, user:
// "they still keep going to the menu ... fix this now"). Each case found so far
// was the check, not the Hamlet: map order, ids and counters that loading
// advances, values a game makes for itself, a guest left on the town view, the
// save a lost expedition writes early. Every one cost a trip to the main menu and
// back, and there was always another.
//
// And a reload here buys nothing the game needs. A guest does not act in the
// Hamlet (its input is held; the host runs the town), and the host's save reaches
// every guest the moment the party embarks -- the raid always starts from it. So
// a difference is now said (log + the guest's banner) and left to the embark to
// put right; the panel's FIX DESYNC still reloads at once for a player who wants
// the view corrected now. Checking stops until the next arrival in the Hamlet.
char g_differs[160] = {};

void AskForHostSave(const char* what) {
    if (g_reload_asked) return;
    g_reload_asked = true;
    strcpy_s(g_differs, what);
    Logf("hamlet: this Hamlet differs from the host's (%s) -- not reloading: the host's save "
         "replaces it when the party embarks (FIX DESYNC in the panel reloads it now)", what);
    ForgetSaves();
}

void PairSaves(int f) {
    while (!g_host_saves[f].empty() && !g_own_saves[f].empty()) {
        const Seen host = g_host_saves[f].front();
        const Seen own = g_own_saves[f].front();
        g_host_saves[f].pop_front();
        g_own_saves[f].pop_front();
        if (host.print == own.print && host.size == own.size) {
            if (g_pairs_matched++ == 0) {
                Logf("hamlet: checked against the host's save -- %s is the same here",
                     kEstateFiles[f]);
            }
            g_reloads_without_match = 0;
            continue;
        }
        char what[96] = {};
        sprintf_s(what, sizeof(what), "%s differs", kEstateFiles[f]);
        AskForHostSave(what);
        return;
    }
    // A host save is due once this game has acted on every input that came before
    // it (the marker, below). The engine saves as it acts, so a due save with no
    // save of this game's to pair it with is an action that did not happen here --
    // a replayed click that missed. Ordered by the inputs, not timed.
    //
    // ...AND THE HOST HAS ACTED AGAIN. Some actions save only when the screen they
    // start has finished animating (the Embark button: the roster is saved as the
    // town gives way to the quest map, ~0.5 s after the click). This game runs that
    // animation itself, starting when the replayed click lands, so its save comes
    // behind the host's -- after the marker. The host's next press, key or wheel
    // came after the host saw that screen; once this game has acted on it too, a
    // save still missing here was never made (2026-10-23: decided at the marker,
    // the Embark click reloaded every guest).
    if (!g_host_saves[f].empty() && g_host_saves[f].front().seq < g_marks_reached[f] &&
        g_own_saves[f].empty() && g_press_marks > g_press_at_mark[f]) {
        char what[96] = {};
        sprintf_s(what, sizeof(what), "the host's game saved %s and this game did not",
                  kEstateFiles[f]);
        AskForHostSave(what);
    }
}

// The marker behind a host save has been reached: every input the host sent before
// that save has been acted on here.
// arg: the file in the low byte, the epoch it was queued in above it.
void OnSaveMark(int arg) {
    const int f = arg & 0xFF;
    if ((arg >> 8) != g_epoch || f >= kEstateFileCount || g_reload_asked || !CheckingHere()) {
        return;
    }
    ++g_marks_reached[f];
    g_press_at_mark[f] = g_press_marks;
    LogV("hamlet: acted on every input before the host's save #%u of %s", g_marks_reached[f],
         kEstateFiles[f]);
    PairSaves(f);
}

// A host press, key or wheel has been acted on here (PairSaves: a missing save).
void OnPressMark(int epoch) {
    if (epoch != g_epoch || g_reload_asked || !CheckingHere()) return;
    ++g_press_marks;
    for (int f = 0; f < kEstateFileCount && !g_reload_asked; ++f) PairSaves(f);
}

// [diag] estate_dump=1 (developer test): every estate save this game makes is
// written to <win64>\estate-dump, so a host/guest pair that "differs" can be
// diffed byte by byte -- the only way the masked fields above were found.
void DumpEstateSave(int f, const void* data, uint32_t size, uint64_t print) {
    static int enabled = -1;
    static char dir[MAX_PATH] = {};
    if (enabled < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcpy_s(dir, ini);
        strcat_s(dir, "estate-dump");
        strcat_s(ini, "ddcoop.ini");
        enabled = DdcIniInt("diag", "estate_dump", 0, ini) ? 1 : 0;
        if (enabled) {
            CreateDirectoryA(dir, nullptr);
            Logf("hamlet: DEVELOPER TEST -- every estate save is copied to %s", dir);
        }
    }
    if (!enabled) return;
    static unsigned n = 0;
    char path[MAX_PATH] = {};
    sprintf_s(path, sizeof(path), "%s\\%03u-%s-%016llX-%s", dir, ++n,
              CurrentRole() == Role::Host ? "host" : "guest",
              static_cast<unsigned long long>(print), kEstateFiles[f]);
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD wrote = 0;
    WriteFile(h, data, size, &wrote, nullptr);
    CloseHandle(h);
}

// One estate file the game is saving, from either of its two write calls.
void NoteEstateSave(const char* name, const void* data, uint32_t size, const char* via) {
    const int f = EstateFileIndex(name);
    if (f < 0) return;
    static const char* seen_via[2] = {};    // proof each instrument fires, once
    for (const char*& s : seen_via) {
        if (s == via) break;
        if (!s) {
            s = via;
            Logf("hamlet: the game's save writer seen (%s) -- %s, %u bytes", via, kEstateFiles[f],
                 size);
            break;
        }
    }
    if (!data || !size || !CheckingHere()) return;
    if (CurrentRole() == Role::Guest && g_parted) {
        if (!g_catching_up) g_parted_saw_save = true;
        return;
    }
    const Seen s{Fingerprint(data, size), size, 0};
    LogV("hamlet: this game saved %s (%u bytes, %016llX)", kEstateFiles[f], size,
         static_cast<unsigned long long>(s.print));
    DumpEstateSave(f, data, size, s.print);
    if (CurrentRole() == Role::Host) {
        HamletSaveMsg m{};
        m.file = static_cast<uint8_t>(f);
        m.size = s.size;
        m.print = s.print;
        SendHamletSave(m);
    } else if (!g_reload_asked) {
        Seen own = s;
        own.seq = g_inputs_received;
        g_own_saves[f].push_back(own);
        PairSaves(f);
    }
}

// A SAVE THIS GAME MADE AND THE HOST DID NOT -- the guest acted on its own (F10,
// or a replayed click that landed on something else and bought it). The host's
// save travels right behind the input that caused it, so it arrives before any
// later host input. Once a later input is here, an own save still without a
// partner was never the host's. Ordered by the inputs, not timed.
void CheckOwnSavesAlone() {
    for (int f = 0; f < kEstateFileCount && !g_reload_asked; ++f) {
        if (g_own_saves[f].empty() || !g_host_saves[f].empty()) continue;
        if (g_own_saves[f].front().seq >= g_inputs_received) continue;
        char what[96] = {};
        sprintf_s(what, sizeof(what), "this game saved %s and the host's did not",
                  kEstateFiles[f]);
        AskForHostSave(what);
    }
}

// THE ENGINE'S SAVE QUEUE (2026-12-07). Storage::WriteFile queues a
// StorageWriteFileCommand that keeps a POINTER to the caller's data; a worker
// thread (0x370150 -> 0x24A180, WindowsStorageDevice) writes it out later. The
// commands sit in two deques (the queue is double-buffered: Storage+0xF8 + slot*0x40,
// size at +0x110 and +0x150 -- 0x24A1C7..0x24A240), popped only after the command
// ran. Both guests of a Death's Door reload unloaded their campaign 1.7 s after
// entering a room, with that room's save still queued: the worker then wrote from,
// and freed, memory the unload had released (ntdll heap fault on the storage thread,
// return 0x24A299). Seen through the write hooks below, which give the Storage.
uintptr_t g_storage = 0;
}  // namespace

bool EngineSaveInFlight() {
    const uintptr_t st = g_storage;
    if (!st) return false;
    uint64_t a = 0, b = 0;
    __try {
        a = *reinterpret_cast<volatile uint64_t*>(st + kStorage_QueueA);
        b = *reinterpret_cast<volatile uint64_t*>(st + kStorage_QueueB);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return a != 0 || b != 0;
}

namespace {
int* WriteFileDetour(uintptr_t self, int* handle, const char* container, const char* name,
                     const void* data, uint32_t size, uintptr_t a7, uint8_t a8, uintptr_t a9) {
    g_storage = self;
    NoteEstateSave(name, data, size, "in a container");
    return g_write_file(self, handle, container, name, data, size, a7, a8, a9);
}

// uint8 Storage::WriteFileAt(Storage*, uint8 device, const char* path, const void* data,
//                            uint32 size) -- 0x248AA0, the same command with a plain
// path (it sets the command's "no container" byte, +0x164).
using WritePathFn = uint8_t (*)(uintptr_t, uint8_t, const char*, const void*, uint32_t);
WritePathFn g_write_path = nullptr;

uint8_t WritePathDetour(uintptr_t self, uint8_t device, const char* path, const void* data,
                        uint32_t size) {
    g_storage = self;
    NoteEstateSave(path, data, size, "by path");
    return g_write_path(self, device, path, data, size);
}

// WHICH SCREEN EACH GAME SHOWS (2026-10-23, user's hand test: "host clicks on
// blacksmith. guest syncs. guest press escapes, desync. host press escapes, exits
// them to the main menu").
//
// The replayed input only means the same thing on a game showing the same screen.
// A guest whose Blacksmith had closed took the host's next Escape as "open the
// game menu", and the host's next clicks landed on that menu's "Exit to Main Menu"
// / "Exit to Desktop". So each game reads which screen it shows from the engine,
// the host sends its own in order with its input, and a guest that differs stops
// replaying the host's input until the two agree again.
//
// THE TOWN (TownUI::Screen::TownDisplay, vtable 0xEC37A8). Its per-frame zoom
// update (0x6E58E0, (display, dt)) runs the building camera: +0x6064 is set when a
// building is opened (0x6D8FC0 -- the click's own path) and cleared when its
// panel is closed (0x6D9550); +0x6050 is which building; +0x58A8 the zoom
// (0 town, 1 zooming in, 2 inside, 3 zooming out). The flag is the screen: it
// changes the moment the click or the Escape is taken, before the camera moves.
//
// THE GAME MENU (UI::Panel::Menu, vtable 0xEE3F10; one per screen, built inside
// UI::Screen::Base). Its show (0x80E340, plays /ui/dungeon/pause) and hide
// (0x80E5A0, /ui/dungeon/unpause) say when it is up -- the engine's own state,
// where input_gate used to guess from Escape presses.
uintptr_t g_base = 0;

using TownUpdateFn = void (*)(uintptr_t display, float dt);
TownUpdateFn g_town_update = nullptr;
uintptr_t g_town = 0;              // the TownDisplay whose update ran last

void TownUpdateDetour(uintptr_t display, float dt) {
    if (display && g_town != display) {
        g_town = display;
        static bool said = false;
        if (!said) {
            said = true;
            Logf("hamlet: the town's screen is seen -- each game can tell which building "
                 "it shows");
        }
    }
    g_town_update(display, dt);
}

// The building this game's town has open (or is opening): its id, a name hash
// (the Blacksmith's is negative). False on the town view.
bool TownBuilding(int* id) {
    *id = 0;
    const uintptr_t t = g_town;
    if (!t || !g_base || Readable(reinterpret_cast<void*>(t)) < 0x6068) return false;
    if (*reinterpret_cast<uintptr_t*>(t) != g_base + kTownDisplayVtable) return false;
    if (!*reinterpret_cast<uint8_t*>(t + kTown_BuildingOpen)) return false;
    *id = *reinterpret_cast<int*>(t + kTown_BuildingId);
    return true;
}

using MenuFn = void (*)(uintptr_t menu, uintptr_t arg);
MenuFn g_menu_show = nullptr;
MenuFn g_menu_hide = nullptr;
using MenuDtorFn = uintptr_t (*)(uintptr_t menu);
MenuDtorFn g_menu_dtor = nullptr;
uintptr_t g_menus_up[8] = {};

void MenuForget(uintptr_t m) {
    for (uintptr_t& u : g_menus_up) {
        if (u == m) u = 0;
    }
}
void MenuShowDetour(uintptr_t m, uintptr_t a) {
    MenuForget(m);
    for (uintptr_t& u : g_menus_up) {
        if (!u) { u = m; break; }
    }
    static bool said = false;
    if (!said) {
        said = true;
        Logf("hamlet: the game menu is seen opening -- the mod knows when it is up");
    }
    LogV("hamlet: the game menu opened");
    g_menu_show(m, a);
}
void MenuHideDetour(uintptr_t m, uintptr_t a) {
    MenuForget(m);
    LogV("hamlet: the game menu closed");
    g_menu_hide(m, a);
}
uintptr_t MenuDtorDetour(uintptr_t m) {
    MenuForget(m);
    return g_menu_dtor(m);
}

// THE EMBARK SCREENS (2026-10-23, user: "it's important for guests to be able to
// discuss what heroes"). The Embark button (TownDisplay::ProgressForwardInternal,
// vtable slot 20, 0x6E2150) moves through panels the town holds inside itself:
// TownUI::Panel::QuestSelect at +0x3478 (the quest map), TownUI::Panel::EmbarkParty
// at +0x3640 (the four party slots, shown with both) and the provisions panel
// (vtable 0xEBDDE8) at +0x3770. A panel's +0x58 is its state: 0 hidden, 2 opening,
// 4 shown, 6 closing -- the same field ProgressForward reads to know where it is.
// The party: EmbarkParty+0x88/+0x90 is the vector of slot widgets; a widget's
// +0x158 -> +0x28 is the Hero in it (null when empty) -- 0x679DF0 walks it so.

int PanelState(uintptr_t panel, uintptr_t vtable) {
    if (*reinterpret_cast<uintptr_t*>(panel) != g_base + vtable) return 0;
    return *reinterpret_cast<int*>(panel + kPanel_State);
}

// 0 neither, 1 the quest map, 2 provisions. A panel opening counts, one closing
// does not: like the building flag, the screen changes as the click is taken.
int EmbarkStage() {
    const uintptr_t t = g_town;
    if (!t || !g_base || Readable(reinterpret_cast<void*>(t)) < 0x6068) return 0;
    if (*reinterpret_cast<uintptr_t*>(t) != g_base + kTownDisplayVtable) return 0;
    auto up = [](int st) { return st == 2 || st == 4; };
    const int quest = PanelState(t + kTown_QuestSelect, kQuestSelectVtable);
    const int prov = PanelState(t + kTown_Provision, kProvisionVtable);
    if (up(prov)) return 2;
    if (up(quest)) return 1;
    // Between the two, one panel closes a few frames before the other opens. The
    // party slots stay up through both and close only on the way back to the
    // town, so they say where this is heading.
    if (up(PanelState(t + kTown_EmbarkParty, kEmbarkPartyVtable))) {
        if (quest == 6) return 2;
        if (prov == 6) return 1;
    }
    return 0;
}

// The party in the embark slots, by Actor guid (its stable id; heroes count in
// roster order), with names. False when the panel is not readable.
bool EmbarkParty(uint32_t guid[4], char names[4][16]) {
    memset(guid, 0, 4 * sizeof(uint32_t));
    memset(names, 0, 4 * 16);
    const uintptr_t t = g_town;
    if (!t || !g_base || Readable(reinterpret_cast<void*>(t)) < 0x6068) return false;
    const uintptr_t p = t + kTown_EmbarkParty;
    if (*reinterpret_cast<uintptr_t*>(p) != g_base + kEmbarkPartyVtable) return false;
    const uintptr_t* w0 = *reinterpret_cast<uintptr_t* const*>(p + kEmbarkParty_SlotsBegin);
    const uintptr_t* w1 = *reinterpret_cast<uintptr_t* const*>(p + kEmbarkParty_SlotsEnd);
    if (!w0 || w1 < w0 || w1 - w0 > 8 ||
        Readable(w0) < static_cast<size_t>(w1 - w0) * sizeof(uintptr_t)) {
        return false;
    }
    for (int k = 0; k < 4 && w0 + k < w1; ++k) {
        const uintptr_t w = w0[k];
        if (!w || Readable(reinterpret_cast<void*>(w + kEmbarkSlot_Drop)) < 8) continue;
        const uintptr_t d = *reinterpret_cast<uintptr_t*>(w + kEmbarkSlot_Drop);
        if (!d || Readable(reinterpret_cast<void*>(d + kDropTarget_Hero)) < 8) continue;
        const uintptr_t hero = *reinterpret_cast<uintptr_t*>(d + kDropTarget_Hero);
        if (!hero || Readable(reinterpret_cast<void*>(hero)) < 0x20) continue;
        guid[k] = ActorGuid(hero);
        char name[48] = {};
        ActorName(hero, name, sizeof(name));
        strncpy_s(names[k], 16, name, _TRUNCATE);
    }
    return true;
}

struct Screen {
    bool inside = false;   // a building is open
    int building = 0;      // which (only when inside)
    bool menu = false;
    int stage = 0;         // EmbarkStage()
    uint32_t party[4] = {};          // only on an embark screen
    char names[4][16] = {};
    bool operator==(const Screen& o) const {
        return inside == o.inside && (!inside || building == o.building) && menu == o.menu &&
               stage == o.stage;
    }
    bool operator!=(const Screen& o) const { return !(*this == o); }
    bool SameParty(const Screen& o) const { return !memcmp(party, o.party, sizeof(party)); }
};

Screen OwnScreen() {
    Screen s;
    s.inside = TownBuilding(&s.building);
    s.menu = GameMenuOpen();
    s.stage = s.inside ? 0 : EmbarkStage();
    if (s.stage) EmbarkParty(s.party, s.names);
    return s;
}

void DescribeScreen(const Screen& s, char* out, size_t n) {
    if (s.menu) sprintf_s(out, n, "the game menu");
    else if (s.inside) sprintf_s(out, n, "a building (%08X)", static_cast<unsigned>(s.building));
    else if (s.stage == 1) sprintf_s(out, n, "the quest map");
    else if (s.stage == 2) sprintf_s(out, n, "the provisions");
    else sprintf_s(out, n, "the town view");
}

void DescribeParty(const Screen& s, char* out, size_t n) {
    out[0] = 0;
    for (int k = 0; k < 4; ++k) {
        if (k) strcat_s(out, n, ", ");
        strcat_s(out, n, s.party[k] ? (s.names[k][0] ? s.names[k] : "?") : "(empty)");
    }
}

void ToMsg(const Screen& s, HamletScreenMsg* m) {
    m->menu = s.menu ? 1 : 0;
    m->inside = s.inside ? 1 : 0;
    m->building = s.building;
    m->stage = static_cast<uint8_t>(s.stage);
    memcpy(m->party, s.party, sizeof(m->party));
    memcpy(m->names, s.names, sizeof(m->names));
}

// Host: the screen last sent, and input held back behind an Escape for a frame.
Screen g_sent_screen;
bool g_sent_valid = false;
bool g_hold_frame = false;
std::deque<HamletInputMsg> g_held;
struct GuestScreen {
    bool known = false;
    bool parted = false;
    Screen screen;
};
GuestScreen g_guest_screens[kMaxPlayers];   // by player seat

// Guest: the host's screen as of the input this game has acted on.
Screen g_host_screen;
bool g_host_known = false;
bool g_party_differs = false;     // guest: same embark screen, another party
std::deque<Screen> g_host_screens_due;   // sent, behind input not yet acted on
int g_screen_epoch = 0;
bool g_reported = false;
unsigned long g_dropped = 0;
unsigned long g_seen_delivered = 0;   // RemoteMirrorDelivered() at the last frame

void ReportScreen() {
    HamletScreenMsg m{};
    ToMsg(OwnScreen(), &m);
    m.parted = g_parted ? 1 : 0;
    SendHamletScreen(m);
    g_reported = true;
}

void ForgetScreens() {
    g_screen_epoch = (g_screen_epoch + 1) & 0xFFFF;
    g_host_screens_due.clear();
    g_host_known = false;
    g_parted = false;
    g_parted_saw_save = false;
    g_catching_up = false;
    g_reported = false;
    g_hold_frame = false;
    g_held.clear();
    g_sent_valid = false;
    g_party_differs = false;
}

// Every input the host sent so far has been handed to this game and the game has
// drawn a frame since (so it has acted on it). Ordered, not timed.
bool Settled() {
    return !RemoteMirrorQueued() && RemoteMirrorDelivered() == g_seen_delivered &&
           g_host_screens_due.empty();
}

void Part(const Screen& own) {
    g_parted = true;
    char mine[48] = {}, host[48] = {};
    DescribeScreen(own, mine, sizeof(mine));
    DescribeScreen(g_host_screen, host, sizeof(host));
    const int dropped = RemoteDropMirror();
    Logf("hamlet: this game shows %s and the host's shows %s -- the host's input is not "
         "replayed here until both show the same screen%s", mine, host,
         dropped ? " (input already queued was dropped)" : "");
    if (own.menu) {
        Logf("hamlet: the game menu is open here -- press Escape to close it and follow the "
             "host again");
    }
    ReportScreen();
}

void Unpart() {
    g_parted = false;
    g_catching_up = false;
    Logf("hamlet: this game shows the same screen as the host's again -- following it");
    ReportScreen();
    if (g_parted_saw_save) {
        g_parted_saw_save = false;
        AskForHostSave("the host's Hamlet changed while this game was not following");
    }
}

// Guest: compare the two screens, once this game has caught up with the host's
// input. may_part: false where the host's screen has only just been learned (a
// screen can take the frame after its input to change); the next host input
// decides then.
void CompareScreens(bool may_part) {
    // NOT skipped once a Hamlet difference was found (2026-12-29). It used to be:
    // a guest that had gone ahead alone (a host click its own game ignored) saved
    // alone, the save check set g_reload_asked, and from then on no press was
    // compared -- the guest replayed the host's clicks on another screen, on to the
    // provisions and the "not much food" warning while the host stood in the town.
    // Whether the host's input means the same thing here is about the screens, not
    // the saves.
    if (!g_host_known || !Settled()) return;
    const Screen own = OwnScreen();
    if (own == g_host_screen) {
        if (g_parted) Unpart();
        // THE PARTY, on the same embark screen. A host's drag replayed here can
        // miss like any click; the input still lands on the same slots, so this
        // is said, not parted on. The host's embark brings its own party anyway
        // (its save reaches every guest), so what is at stake is the guests
        // seeing the right heroes while the party is picked.
        const bool differs = own.stage && !own.SameParty(g_host_screen);
        static uint32_t agreed[4] = {};
        if (own.stage && !differs && memcmp(agreed, own.party, sizeof(agreed))) {
            memcpy(agreed, own.party, sizeof(agreed));
            char mine[96] = {};
            DescribeParty(own, mine, sizeof(mine));
            LogV("hamlet: the embark party here is the host's (%s)", mine);
        }
        if (differs != g_party_differs) {
            g_party_differs = differs;
            char mine[96] = {}, host[96] = {};
            DescribeParty(own, mine, sizeof(mine));
            DescribeParty(g_host_screen, host, sizeof(host));
            if (differs) {
                Logf("hamlet: this game's embark party (%s) is not the host's (%s) -- the host's "
                     "is the one that sets off", mine, host);
            } else {
                Logf("hamlet: this game's embark party is the host's again (%s)", host);
            }
        }
        return;
    }
    if (!g_parted) {
        if (!may_part) return;
        Part(own);
    }
    // INSIDE A BUILDING THE HOST IS NOT IN: there is nothing for this game to wait
    // for -- the host will not come back to close it. The engine's own way back to
    // the town view is loading the campaign, which is what FIX DESYNC does.
    if (own.inside && !own.menu &&
        (!g_host_screen.inside || own.building != g_host_screen.building)) {
        AskForHostSave("this game has a building open that the host's has not");
    }
    // ON AN EMBARK SCREEN THE HOST HAS LEFT for the town view: the same -- the
    // host's input will not bring this game back; loading the campaign does.
    if (own.stage && !own.menu && !own.inside && !g_host_screen.inside &&
        !g_host_screen.stage) {
        AskForHostSave("this game shows the embark screens and the host's has gone back to "
                       "the town");
    }
}

// THE COMPARISON AT THE PRESS'S OWN TURN (2026-12-29). A host press that arrives
// while this game is still replaying earlier input (the mouse moves stream in just
// before every click) used to skip the comparison -- CompareScreens wants Settled()
// -- and was replayed unchecked. A press the host's own game ignored (its town-event
// notice still opening) then went through here: this game went on to the estate map
// and the provisions while the host stood in the town. Now a marker in front of such
// a press compares the screens once everything before it has been acted on; parting
// drops the queued press with the rest.
void OnBeforePressMark(int epoch) {
    if (epoch != g_screen_epoch || !g_host_known || g_parted) return;
    const Screen own = OwnScreen();
    if (own != g_host_screen) Part(own);
}

// The marker behind the host's screen change: every input before it acted on.
void OnScreenMark(int epoch) {
    if (epoch != g_screen_epoch || g_host_screens_due.empty()) return;
    g_host_screen = g_host_screens_due.front();
    g_host_screens_due.pop_front();
    g_host_known = true;
    char host[48] = {};
    DescribeScreen(g_host_screen, host, sizeof(host));
    LogV("hamlet: acted on every input before the host's screen became %s", host);
    CompareScreens(false);
}

// THE HOST'S ANSWER TO ITS EMBARK WARNING (2026-12-10, player report: "the second
// player will get stuck on the embark screen"). The host's click on its own
// warning ("continue without a full contingent?", "not much food") is not sent --
// the guests have no such dialog -- so the host moved on to the next embark panel
// with no input behind it. Parting is decided on the host's inputs, so every guest
// stayed a panel behind until the host clicked again, and that click was dropped.
// The host now sends kMirrorDecide in place of the answer, behind its new screen:
// once this game has acted on everything before it (Settled), the screens are
// compared as for a press, and a guest left behind parts and CatchUpEmbark
// presses its own Embark. Deciding any earlier raced the host's replayed clicks
// (a screen can change a frame after its input).
bool g_decide_due = false;   // guest: the host's decide marker was reached

void OnDecideMark(int epoch) {
    if (epoch == g_screen_epoch) g_decide_due = true;
}

// A GUEST BEHIND ON THE EMBARK SCREENS catches up with its own Embark button.
// After a reload (or a missed click) a guest can stand on the town view while the
// host picks the party on the quest map; the host's input is not replayed there,
// and the host would have to go back and press Embark again. The button's own
// routine, TownDisplay::ProgressForwardInternal (vtable slot 20, 0x6E2150), opens
// the next embark panel -- called here on this game's town, as a click on its
// button would. Its second argument only reaches the button's sound, which does
// not read it. Only ever forward and only to where the host already is: the last
// step from provisions is the embark itself, which a guest's game refuses anyway.
using ProgressFn = void (*)(uintptr_t town, uintptr_t unused);
bool g_progress_ok = false;          // the routine and its vtable slot are this build's
int g_caught_up_from = -1;           // the stage this game pressed forward from

// THE EMBARK BUTTON'S CONFIRM DIALOGS (2026-12-06, player reports: "the second
// player will get stuck on the embark screen ... that menu always stuck on screen
// whenever we go into a dungeon"; "if the Host starts a mission before the team
// has updated the guest will have three units and the popup that warns you will
// be unclickable").
//
// ProgressForwardInternal (0x6E2150) checks the party on the quest map and the
// supplies on the provisions panel; whatever it has to say goes to a
// ConfirmDialog (ConfirmDialog::System::Show 0x7C7200; the system's pointer is at
// 0x118E5D0) with Yes/No or a lone OK. A guest replays the host's Embark click, so
// a guest whose party was not the host's yet (a drag not replayed: three heroes)
// got a dialog the host never saw. A guest's own clicks are held in the Hamlet,
// so nobody could answer it -- and the dialog system is global: the dialog
// outlived the town and stayed over the dungeon.
//
// Now a following guest never shows a dialog the Embark button raises; it takes
// the host's answer through the engine's own button callbacks instead (a dialog
// is text[0x200], then its buttons: a vector at +0x200/+0x208, 0x148 apart, each
// with its std::function's callable at +0xB8 -- what the button's click runs):
//  - catching up (CatchUpEmbark: the host is already past this panel, so it said
//    Yes or had nothing to answer): the first button runs, Yes. A lone OK (this
//    party cannot set off at all) runs OK, which gives the party slots back.
//  - the host's own click, replayed: the last button runs, No / OK, as a player
//    backing out would -- it gives the party slots back. If the host went on,
//    this game is now a panel behind and catches up as above.
// The host's clicks on ITS embark dialog are not sent: on a guest, which has
// none, they would land on the quest map or the provisions under it. The guests
// follow the host's answer by the panel it leads to.
using DialogShowFn = void (*)(uintptr_t system, uintptr_t dialog);
constexpr unsigned char kDialogShowPrologue[] = {0x48, 0x89, 0x5C, 0x24, 0x18, 0x55, 0x56, 0x57,
                                                 0x41, 0x54, 0x41, 0x55, 0x41, 0x56};
DialogShowFn g_dialog_show = nullptr;
ProgressFn g_progress_orig = nullptr;
int g_progress_depth = 0;            // inside the Embark button's routine
bool g_progress_catchup = false;     // ...called by CatchUpEmbark
bool g_host_embark_dialog = false;   // host: its Embark button's dialog is up
bool g_test_dismiss_dialogs = false; // [diag] test_take_loot: see TestDismissDialogs
unsigned g_swallowed_buttons = 0;    // host: presses not sent, so their releases are not
int g_swallowed_key = 0;
bool g_send_decide = false;          // host: an answer was swallowed; send kMirrorDecide

// Dialogs waiting or shown (the system's queue: map +0x08, start +0x18, size +0x20).
size_t DialogsOpen() {
    if (!g_base) return 0;
    const void* at = reinterpret_cast<const void*>(g_base + kDialogSystem);
    if (Readable(at) < 8) return 0;
    const uintptr_t sys = *reinterpret_cast<const uintptr_t*>(at);
    if (!sys || Readable(reinterpret_cast<void*>(sys + kDialogSystem_Count)) < 8) return 0;
    return *reinterpret_cast<const size_t*>(sys + kDialogSystem_Count);
}

bool RunDialogButton(uintptr_t button) {
    const uintptr_t callable = *reinterpret_cast<const uintptr_t*>(button + kDialogButton_Callable);
    if (!callable) return false;           // a button that only closes the dialog
    __try {
        const uintptr_t vt = *reinterpret_cast<const uintptr_t*>(callable);
        reinterpret_cast<void (*)(uintptr_t)>(*reinterpret_cast<const uintptr_t*>(vt + kFuncVt_Call))(
            callable);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

void AnswerEmbarkDialog(uintptr_t dialog) {
    char text[160] = {};
    strncpy_s(text, reinterpret_cast<const char*>(dialog), _TRUNCATE);
    for (char* c = text; *c; ++c) {
        if (*c == '\n' || *c == '\r') *c = ' ';
    }
    const uintptr_t b = *reinterpret_cast<const uintptr_t*>(dialog + kDialog_Buttons);
    const uintptr_t e = *reinterpret_cast<const uintptr_t*>(dialog + kDialog_Buttons + 8);
    const size_t n = (b && e > b) ? (e - b) / kDialogButton_Size : 0;
    if (n == 0) {
        Logf("hamlet: this game's Embark warning (\"%s\") was not shown -- the host decides", text);
        return;
    }
    const bool yes = g_progress_catchup && n >= 2;
    const size_t k = yes ? 0 : n - 1;
    const bool ran = RunDialogButton(b + k * kDialogButton_Size);
    if (yes) {
        Logf("hamlet: this game's Embark warning (\"%s\") was not shown -- the host has already "
             "gone on, so this game goes on too", text);
    } else if (g_progress_catchup) {
        Logf("hamlet: this game's party cannot set off (\"%s\") -- it waits for the host's "
             "embark, which brings the host's party", text);
    } else {
        Logf("hamlet: the host's Embark gave this game a warning (\"%s\") -- not shown here; "
             "this game follows the host's answer%s", text, ran ? "" : " (nothing to undo)");
    }
}

void DialogShowDetour(uintptr_t system, uintptr_t dialog) {
    // DEVELOPER TEST ONLY (armed by [diag] test_take_loot while its loot screen is
    // open): "not enough room in inventory" would wait for a click nobody makes.
    if (g_test_dismiss_dialogs && dialog) {
        const uintptr_t b = *reinterpret_cast<const uintptr_t*>(dialog + kDialog_Buttons);
        const uintptr_t e = *reinterpret_cast<const uintptr_t*>(dialog + kDialog_Buttons + 8);
        const size_t n = (b && e > b) ? (e - b) / kDialogButton_Size : 0;
        if (n) RunDialogButton(b + (n - 1) * kDialogButton_Size);
        Logf("loot: DEVELOPER TEST -- the game's dialog was answered (its last button)");
        return;
    }
    if (g_progress_depth > 0 && dialog && NetPeerConnected() &&
        CurrentGameState() == kHamlet) {
        if (CurrentRole() == Role::Guest) {
            AnswerEmbarkDialog(dialog);
            return;
        }
        if (CurrentRole() == Role::Host) {
            g_host_embark_dialog = true;
            LogV("hamlet: the host's Embark raised a warning -- its answer is not replayed on "
                 "the guests, they follow the panel it leads to");
        }
    }
    g_dialog_show(system, dialog);
}

void ProgressForwardDetour(uintptr_t town, uintptr_t unused) {
    ++g_progress_depth;
    g_progress_orig(town, unused);
    --g_progress_depth;
}

// [diag] test_embark_warning=1 (developer builds; test only). HOST: once in the
// Hamlet, presses its own Embark once (town view -> quest map), so the guests
// follow onto the quest map. GUEST: once on the quest map with the host there
// too, presses its own Embark as the host's replayed click would -- with this
// game's party (empty or short) that raises the warning that used to stay up.
// Pass: "warning ... not shown here", no dialog left (DialogsOpen() == 0).
void TestEmbarkWarning(int own_stage, int host_stage, bool host_known) {
    static int mode = -1;
    static bool done = false;
    if (mode < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        mode = static_cast<int>(DdcIniInt("diag", "test_embark_warning", 0, ini));
        if (mode) Logf("hamlet: TEST -- this game presses Embark by itself (test_embark_warning)");
    }
    if (!mode || done || !g_progress_ok || !g_town || EngineTweensRunning() != 0) return;
    const uintptr_t t = g_town;
    if (Readable(reinterpret_cast<void*>(t)) < 0x6068 ||
        *reinterpret_cast<uintptr_t*>(t) != g_base + kTownDisplayVtable) {
        return;
    }
    const int quest = PanelState(t + kTown_QuestSelect, kQuestSelectVtable);
    if (quest != 0 && quest != 4) return;
    if (CurrentRole() == Role::Host) {
        static DWORD since = 0;
        if (own_stage != 0) return;
        if (!since) since = GetTickCount();
        if (GetTickCount() - since < 8000) return;    // test pacing only: let the guests settle
        done = true;
        Logf("hamlet: TEST -- the host presses its Embark (town view -> quest map)");
        reinterpret_cast<ProgressFn>(g_base + kProgressForward)(t, 0);
        return;
    }
    if (!host_known || host_stage != 1 || !Settled()) return;
    static bool stepped = false;
    if (own_stage == 0 && !stepped) {
        stepped = true;   // as CatchUpEmbark would once the host clicks again
        Logf("hamlet: TEST -- this guest steps onto the quest map first");
        reinterpret_cast<ProgressFn>(g_base + kProgressForward)(t, 0);
        return;
    }
    if (own_stage != 1 && own_stage != 2) return;
    static int pressed_on = 0;
    if (own_stage == pressed_on) return;
    pressed_on = own_stage;
    if (own_stage == 2) done = true;   // provisions: set off with nothing bought -> a warning
    Logf("hamlet: TEST -- this guest presses Embark on the quest map as the host's click would "
         "(dialogs open before: %zu)", DialogsOpen());
    reinterpret_cast<ProgressFn>(g_base + kProgressForward)(t, 0);
    Logf("hamlet: TEST -- after the press: dialogs open %zu, this game on stage %d", DialogsOpen(),
         EmbarkStage());
}

void CatchUpEmbark() {
    if (!g_progress_ok || !g_parted || !g_host_known || g_reload_asked || !Settled()) return;
    const Screen own = OwnScreen();
    if (own.menu || own.inside || g_host_screen.inside || own.stage >= g_host_screen.stage) {
        if (own.stage != g_caught_up_from) g_caught_up_from = -1;
        return;
    }
    if (g_caught_up_from == own.stage) return;          // pressed; the panel is opening
    const uintptr_t t = g_town;
    const int quest = PanelState(t + kTown_QuestSelect, kQuestSelectVtable);
    const int prov = PanelState(t + kTown_Provision, kProvisionVtable);
    if ((quest != 0 && quest != 4) || (prov != 0 && prov != 4) || EngineTweensRunning() != 0) {
        return;                                          // still moving; next frame
    }
    const uintptr_t slot = *reinterpret_cast<uintptr_t*>(*reinterpret_cast<uintptr_t*>(t) + 20 * 8);
    if (slot != g_base + kProgressForward) return;
    g_caught_up_from = own.stage;
    g_catching_up = true;
    char mine[48] = {}, host[48] = {};
    DescribeScreen(own, mine, sizeof(mine));
    DescribeScreen(g_host_screen, host, sizeof(host));
    Logf("hamlet: this game is on %s and the host's on %s -- pressing this game's Embark "
         "button to catch up", mine, host);
    g_progress_catchup = true;
    reinterpret_cast<ProgressFn>(slot)(t, 0);
    g_progress_catchup = false;
}

// A GUEST ON THE TOWN VIEW WHILE THE HOST IS IN A BUILDING (2026-10-25, release
// 1.1.1 hand test: the guests reloaded after a recruit, came back on the town view
// while the host was still in the Stage Coach, could not follow -- the host's
// input only means the same thing on the same screen -- and the next recruit
// happened on the host alone: another reload).
//
// The guest opens the same building itself, by the engine's own click path. A
// click on a building is the button callback 0x6E7930, which calls 0x6D8FC0
// (TownDisplay, building descriptor): it stores the descriptor at +0x6010, sets
// +0x6064 and starts the zoom; the town's own update (0x6E58E0) then opens the
// panel (0x6D9370). The descriptor (0x54 bytes) is this game's own: each building
// widget in the vector at TownDisplay+0x5548..+0x5550 holds one at +0xA4, with the
// building's id at +0xE4 (= descriptor +0x40 = TownDisplay+0x6050, what the
// screens compare). Only from rest: town view, no menu, no panel or tween moving.
constexpr unsigned char kTownOpenPrologue[] = {0x48, 0x89, 0x5C, 0x24, 0x18, 0x57};
bool g_open_ok = false;           // 0x6D8FC0 checked against this build
int g_opened_for = 0;             // the building this game last opened to catch up

void CatchUpBuilding() {
    if (!g_open_ok || !g_parted || !g_host_known || g_reload_asked || !Settled()) return;
    const Screen own = OwnScreen();
    if (!g_host_screen.inside || own.inside || own.menu || own.stage || g_host_screen.menu) {
        if (!g_host_screen.inside) g_opened_for = 0;
        return;
    }
    if (g_opened_for == g_host_screen.building) return;   // asked; the zoom is starting
    const uintptr_t t = g_town;
    if (!t || Readable(reinterpret_cast<void*>(t)) < 0x6068 ||
        *reinterpret_cast<uintptr_t*>(t) != g_base + kTownDisplayVtable) {
        return;
    }
    if (*reinterpret_cast<int*>(t + kTown_Busy) != 0 || EngineTweensRunning() != 0) return;
    const uintptr_t* it = *reinterpret_cast<uintptr_t* const*>(t + kTown_BuildingsBegin);
    const uintptr_t* end = *reinterpret_cast<uintptr_t* const*>(t + kTown_BuildingsEnd);
    if (!it || end < it || end - it > 64) return;
    for (; it != end; ++it) {
        const uintptr_t w = *it;
        if (!w || Readable(reinterpret_cast<void*>(w)) < 0xF8) continue;
        if (*reinterpret_cast<const int*>(w + kBuildingWidget_Id) != g_host_screen.building) continue;
        unsigned char desc[0x54] = {};
        memcpy(desc, reinterpret_cast<const void*>(w + kBuildingWidget_Desc), sizeof(desc));
        g_opened_for = g_host_screen.building;
        char host[48] = {};
        DescribeScreen(g_host_screen, host, sizeof(host));
        Logf("hamlet: this game is on the town view and the host's in %s -- opening the same "
             "building here to catch up", host);
        reinterpret_cast<void (*)(uintptr_t, const void*)>(g_base + kTownOpenBuilding)(t, desc);
        return;
    }
    static int said_for = 0;
    if (said_for != g_host_screen.building) {
        said_for = g_host_screen.building;
        Logf("hamlet: the host's building (%08X) is not among this town's buildings -- this "
             "game waits on the town view", static_cast<unsigned>(g_host_screen.building));
    }
}

} // namespace

void InstallHamletMirror(uintptr_t base) {
    if (!base) return;
    g_base = base;
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) return;
    static const unsigned char kA[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0x1D};
    static const unsigned char kB[] = {0x48, 0x83, 0xEC, 0x38, 0x48, 0x8B, 0x05};
    void* o = nullptr;
    if (HookChecked(base + kEmbarkA, kA, sizeof(kA), reinterpret_cast<void*>(&EmbarkDetourA), &o,
                    "the embark")) {
        g_embark_a = reinterpret_cast<EmbarkFn>(o);
    }
    o = nullptr;
    if (HookChecked(base + kEmbarkB, kB, sizeof(kB), reinterpret_cast<void*>(&EmbarkDetourB), &o,
                    "the second embark")) {
        g_embark_b = reinterpret_cast<EmbarkFn>(o);
    }
    static const unsigned char kWrite[] = {0x40, 0x53, 0x55, 0x56, 0x57, 0x41, 0x56, 0x41, 0x57,
                                           0x48, 0x83, 0xEC, 0x28};
    o = nullptr;
    if (HookChecked(base + kStorage_WriteFile, kWrite, sizeof(kWrite), reinterpret_cast<void*>(&WriteFileDetour),
                    &o, "the game's save writer",
                    "the Hamlet is shown but not checked against the host's saves")) {
        g_write_file = reinterpret_cast<WriteFileFn>(o);
    }
    static const unsigned char kWritePath[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x55, 0x56, 0x57,
                                               0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x30};
    o = nullptr;
    if (HookChecked(base + kStorage_WritePath, kWritePath, sizeof(kWritePath),
                    reinterpret_cast<void*>(&WritePathDetour), &o, "the game's second save writer",
                    "saves written by path are not checked against the host's")) {
        g_write_path = reinterpret_cast<WritePathFn>(o);
    }
    static const unsigned char kMatch[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x81, 0xEC, 0xC0};
    static const unsigned char kOffline[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x7C, 0x24, 0x10};
    o = nullptr;
    if (HookChecked(base + kTown_EnterMatch, kMatch, sizeof(kMatch), reinterpret_cast<void*>(&EnterMatchDetour),
                    &o, "the Circus match")) {
        g_enter_match = reinterpret_cast<MatchFn>(o);
    }
    o = nullptr;
    if (HookChecked(base + kTown_GoOffline, kOffline, sizeof(kOffline),
                    reinterpret_cast<void*>(&OfflineMatchDetour), &o, "the offline Circus match")) {
        g_offline_match = reinterpret_cast<OfflineFn>(o);
    }
    const char* const kNoScreen = "guests are not checked for showing the host's screen";
    static const unsigned char kProgress[] = {0x40, 0x55, 0x53, 0x56, 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0xAC, 0x24};
    g_progress_ok = !memcmp(reinterpret_cast<void*>(base + kProgressForward), kProgress,
                            sizeof(kProgress));
    if (!g_progress_ok) {
        Logf("hamlet: the town's Embark button is not where this build has it -- a guest "
             "left behind on the embark screens waits for the host to press Embark again");
    } else if (!memcmp(reinterpret_cast<void*>(base + kDialogShow), kDialogShowPrologue,
                       sizeof(kDialogShowPrologue))) {
        // Both or neither: the dialog hook only acts inside the Embark button's routine.
        o = nullptr;
        if (HookChecked(base + kProgressForward, kProgress, sizeof(kProgress),
                        reinterpret_cast<void*>(&ProgressForwardDetour), &o,
                        "the town's Embark button")) {
            g_progress_orig = reinterpret_cast<ProgressFn>(o);
            o = nullptr;
            if (HookChecked(base + kDialogShow, kDialogShowPrologue, sizeof(kDialogShowPrologue),
                            reinterpret_cast<void*>(&DialogShowDetour), &o,
                            "the game's confirm dialogs")) {
                g_dialog_show = reinterpret_cast<DialogShowFn>(o);
            }
        }
    }
    if (g_progress_ok && !g_dialog_show) {
        Logf("hamlet: the game's confirm dialogs are not where this build has them -- an Embark "
             "warning on a guest can stay on its screen");
    }
    g_open_ok = !memcmp(reinterpret_cast<void*>(base + kTownOpenBuilding), kTownOpenPrologue,
                        sizeof(kTownOpenPrologue));
    if (!g_open_ok) {
        Logf("hamlet: the town's building-open routine is not where this build has it -- a "
             "guest left on the town view waits for the host to come back out");
    }
    static const unsigned char kTown[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x48, 0x89,
                                          0x70, 0x18, 0x57, 0x48, 0x81, 0xEC, 0x00, 0x01};
    o = nullptr;
    if (HookChecked(base + kTown_Update, kTown, sizeof(kTown), reinterpret_cast<void*>(&TownUpdateDetour),
                    &o, "the town's building camera", kNoScreen)) {
        g_town_update = reinterpret_cast<TownUpdateFn>(o);
    }
    static const unsigned char kShow[] = {0x4C, 0x8B, 0xDC, 0x53, 0x55, 0x56, 0x57, 0x48, 0x83,
                                          0xEC, 0x68, 0x48, 0x8B, 0xF1};
    static const unsigned char kHide[] = {0x4C, 0x8B, 0xDC, 0x53, 0x48, 0x83, 0xEC, 0x70, 0x48,
                                          0x8B, 0xD9};
    static const unsigned char kDtor[] = {0x48, 0x89, 0x4C, 0x24, 0x08, 0x53, 0x57, 0x48, 0x83,
                                          0xEC, 0x38, 0x48, 0x8B, 0xF9};
    // All three or none: a menu seen opening and never closing would hold a
    // guest's input for good.
    if (!memcmp(reinterpret_cast<void*>(base + kGameMenu_Show), kShow, sizeof(kShow)) &&
        !memcmp(reinterpret_cast<void*>(base + kGameMenu_Hide), kHide, sizeof(kHide)) &&
        !memcmp(reinterpret_cast<void*>(base + kGameMenu_Destroy), kDtor, sizeof(kDtor))) {
        o = nullptr;
        if (HookChecked(base + kGameMenu_Hide, kHide, sizeof(kHide), reinterpret_cast<void*>(&MenuHideDetour),
                        &o, "the game menu's close", kNoScreen)) {
            g_menu_hide = reinterpret_cast<MenuFn>(o);
        }
        o = nullptr;
        if (HookChecked(base + kGameMenu_Destroy, kDtor, sizeof(kDtor), reinterpret_cast<void*>(&MenuDtorDetour),
                        &o, "the game menu's teardown", kNoScreen)) {
            g_menu_dtor = reinterpret_cast<MenuDtorFn>(o);
        }
        o = nullptr;
        if (g_menu_hide && g_menu_dtor &&
            HookChecked(base + kGameMenu_Show, kShow, sizeof(kShow), reinterpret_cast<void*>(&MenuShowDetour),
                        &o, "the game menu's open", kNoScreen)) {
            g_menu_show = reinterpret_cast<MenuFn>(o);
        }
    } else {
        Logf("hamlet: the game menu is not where this build has it -- %s", kNoScreen);
    }
}

void HamletMirrorHostEvent(const void* ev) {
    if (!ev || CurrentRole() != Role::Host || !NetPeerConnected()) return;
    if (CurrentGameState() != kHamlet) return;
    // THE HOST'S GAME MENU IS ITS OWN. Its Options, its Exit, are nothing the
    // guests' games should do; on a guest the same clicks land on the town.
    if (GameMenuOpen()) return;
    int w = 0, h = 0;
    if (!GetWindowMetrics(&w, &h) || w <= 0 || h <= 0) return;
    unsigned type = 0;
    memcpy(&type, ev, sizeof(type));
    // THE HOST'S ANSWER TO ITS EMBARK WARNING stays on the host (see
    // DialogShowDetour): the guests have no such dialog under these clicks.
    if (g_host_embark_dialog && DialogsOpen() == 0) g_host_embark_dialog = false;
    if (type == kSdlMouseButtonDown || type == kSdlMouseButtonUp) {
        const unsigned bit = 1u << (static_cast<const unsigned char*>(ev)[16] & 7);
        if (type == kSdlMouseButtonDown && g_host_embark_dialog) {
            g_swallowed_buttons |= bit;
            return;
        }
        if (type == kSdlMouseButtonUp && (g_swallowed_buttons & bit)) {
            g_swallowed_buttons &= ~bit;
            g_send_decide = true;
            return;
        }
    } else if (type == kSdlKeyDown || type == kSdlKeyUp) {
        const int key = Get32(ev, 20);
        if (type == kSdlKeyDown && g_host_embark_dialog) {
            g_swallowed_key = key;
            return;
        }
        if (type == kSdlKeyUp && g_swallowed_key && key == g_swallowed_key) {
            g_swallowed_key = 0;
            g_send_decide = true;
            return;
        }
    }
    HamletInputMsg m{};
    switch (type) {
    case kSdlMouseMotion: {
        // Where the mouse is, for the hover the windows show; a rate, not a
        // decision -- clicks carry their own position.
        static DWORD last = 0;
        const DWORD now = GetTickCount();
        if (now - last < 66) return;
        last = now;
        m.kind = kMirrorMove;
        ToLayout(Get32(ev, 20), Get32(ev, 24), w, h, &m.x, &m.y);
        break;
    }
    case kSdlMouseButtonDown:
    case kSdlMouseButtonUp: {
        const unsigned char button = static_cast<const unsigned char*>(ev)[16];
        const bool down = type == kSdlMouseButtonDown;
        if (button == kButtonLeft) m.kind = down ? kMirrorLeftDown : kMirrorLeftUp;
        else if (button == kButtonRight) m.kind = down ? kMirrorRightDown : kMirrorRightUp;
        else return;
        ToLayout(Get32(ev, 20), Get32(ev, 24), w, h, &m.x, &m.y);
        break;
    }
    case kSdlMouseWheel:
        m.kind = kMirrorWheel;
        m.value = Get32(ev, 20);
        break;
    case kSdlKeyDown:
    case kSdlKeyUp:
        if (static_cast<const unsigned char*>(ev)[13]) return;   // a held key's repeats
        m.kind = type == kSdlKeyDown ? kMirrorKeyDown : kMirrorKeyUp;
        m.value = Get32(ev, 20);
        break;
    default:
        return;
    }
    // AN ESCAPE WAITS ONE FRAME. In a building it closes the building -- the
    // guests must do the same; on the town view it opens the host's game menu --
    // the guests must not (a guest's menu under the host's next clicks was "Exit
    // to Desktop"). Which one it was is known once the game has taken it, so the
    // Escape, and whatever follows it in the same frame, goes out at the end of
    // the frame or not at all (HamletCheckFrame).
    if (!g_hold_frame && m.kind == kMirrorKeyDown && m.value == 27) g_hold_frame = true;
    if (g_hold_frame) {
        g_held.push_back(m);
        return;
    }
    SendHamletInput(m);
}

void OnPeerHamletInput(const HamletInputMsg& m) {
    if (CurrentRole() != Role::Guest || CurrentGameState() != kHamlet) return;
    int w = 0, h = 0;
    if (!GetWindowMetrics(&w, &h) || w <= 0 || h <= 0) return;
    static bool said = false;
    if (!said) {
        said = true;
        Logf("hamlet: showing the host's Hamlet here as the host uses it");
    }
    ++g_inputs_received;
    if (CheckingHere() && !g_reload_asked) CheckOwnSavesAlone();
    if (m.kind == kMirrorDecide) {           // no input: a point to decide at
        RemoteInjectMark(&OnDecideMark, g_screen_epoch);
        return;
    }
    // THE SCREENS FIRST: the host's input means the same thing here only on the
    // same screen. A press, a key or the wheel is where a parting is decided:
    // the host acted after seeing its own screen, and this game has had every
    // earlier input and a frame to act on it.
    if (m.kind != kMirrorMove) {
        if (Settled()) CompareScreens(true);
        else if (g_host_known && !g_parted) RemoteInjectMark(&OnBeforePressMark, g_screen_epoch);
    }
    if (g_parted || !g_host_known) {
        ++g_dropped;
        return;
    }
    // Back from layout units to this window, whatever its shape: the host's
    // click lands on the same building or button here.
    float fx = 0.0f, fy = 0.0f;
    LayoutToWindow(m.x / 16.0f, m.y / 16.0f, w, h, &fx, &fy);
    int x = static_cast<int>(fx + 0.5f), y = static_cast<int>(fy + 0.5f);
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x >= w) x = w - 1;
    if (y >= h) y = h - 1;
    switch (m.kind) {
    case kMirrorWheel:
    case kMirrorKeyDown:
    case kMirrorKeyUp:
        RemoteInjectMirror(m.kind, m.value, 0);
        break;
    default:
        RemoteInjectMirror(m.kind, x, y);
        break;
    }
    if (m.kind != kMirrorMove) RemoteInjectMark(&OnPressMark, g_epoch);
}

void OnPeerHamletSave(const HamletSaveMsg& m) {
    if (CurrentRole() != Role::Guest || m.file >= kEstateFileCount) return;
    if (!CheckingHere() || g_reload_asked) return;
    if (g_parted) {
        g_parted_saw_save = true;
        return;
    }
    LogV("hamlet: the host saved %s (%u bytes, %016llX)", kEstateFiles[m.file], m.size,
         static_cast<unsigned long long>(m.print));
    g_host_saves[m.file].push_back(Seen{m.print, m.size, g_host_count[m.file]++});
    PairSaves(m.file);
    // Behind the host's inputs that led to this save (they came first, in order).
    RemoteInjectMark(&OnSaveMark, (g_epoch << 8) | m.file);
}

int EngineTweensRunning() {
    if (!g_base) return -1;
    const void* at = reinterpret_cast<const void*>(g_base + kGlobal_Tweens);
    if (Readable(at) < 8) return -1;
    return static_cast<int>(*reinterpret_cast<const uint64_t*>(at));
}

void HamletCheckFrame() {
    // Both sides count from the moment this game is in the Hamlet with the host's
    // campaign loaded: arriving there -- from a load, a reload or a raid -- is when
    // the two estates are the same by construction.
    const int st = CurrentGameState();
    if (st != g_last_state) {
        if (st == kHamlet || g_last_state == kHamlet) {
            // THE HOST'S QUEUED INPUT IS FOR THE HAMLET THIS GAME JUST LEFT (or has not
            // reached). Kept, it survived a reload: a guest back from the host's save
            // still held a step queued before it (2026-10-23 hand test, "roster
            // differs" twice after reloads) and replayed it into the new Hamlet.
            if (CurrentRole() == Role::Guest) {
                const int dropped = RemoteDropMirror();
                if (dropped) Logf("hamlet: dropped %d of the host's inputs queued for the Hamlet "
                                  "this game %s", dropped, st == kHamlet ? "has just reached"
                                                                         : "has just left");
            }
            ForgetSaves();
            ForgetScreens();
            g_reload_asked = false;
            g_differs[0] = 0;
            for (GuestScreen& g : g_guest_screens) g = GuestScreen{};
        }
        g_last_state = st;
    }
    const bool here = CurrentRole() != Role::None && NetPeerConnected() && st == kHamlet;
    if (!here) {
        if (g_reported || g_sent_valid || g_parted) ForgetScreens();
        for (GuestScreen& g : g_guest_screens) g = GuestScreen{};
        return;
    }
    if (CurrentRole() == Role::Host) {
        if (g_hold_frame) {
            g_hold_frame = false;
            if (GameMenuOpen()) {
                LogV("hamlet: the host's Escape opened its game menu -- not shown to the guests");
            } else {
                for (const HamletInputMsg& m : g_held) SendHamletInput(m);
            }
            g_held.clear();
        }
        // menu stays 0: the host's own game menu is never shown to the guests, so
        // a guest's screen should match the host's without it.
        Screen own = OwnScreen();
        own.menu = false;
        TestEmbarkWarning(own.stage, 0, false);
        if (!g_sent_valid || own != g_sent_screen || !own.SameParty(g_sent_screen)) {
            HamletScreenMsg m{};
            ToMsg(own, &m);
            SendHamletScreen(m);
            g_sent_screen = own;
            g_sent_valid = true;
        }
        // The answer was acted on in the frame before this one, so the screen it
        // led to has just gone out: the guests decide behind it.
        if (g_send_decide) {
            g_send_decide = false;
            HamletInputMsg d{};
            d.kind = kMirrorDecide;
            SendHamletInput(d);
        }
        return;
    }
    // Guest.
    g_seen_delivered = RemoteMirrorDelivered();
    if (!g_reported) ReportScreen();      // the host answers with its own screen
    if (g_parted) CompareScreens(false);  // back together once both agree
    if (g_decide_due && !g_parted && Settled()) {
        g_decide_due = false;
        LogV("hamlet: the host answered its Embark warning -- comparing the screens");
        CompareScreens(true);
    }
    if (g_parted) CatchUpEmbark();
    if (g_parted) CatchUpBuilding();
    if (CurrentRole() == Role::Guest) {
        TestEmbarkWarning(OwnScreen().stage, g_host_screen.stage, g_host_known);
    }
}

void OnPeerHamletScreen(const HamletScreenMsg& m) {
    Screen s;
    s.inside = m.inside != 0;
    s.building = m.building;
    s.menu = m.menu != 0;
    s.stage = m.stage;
    memcpy(s.party, m.party, sizeof(s.party));
    memcpy(s.names, m.names, sizeof(s.names));
    for (auto& n : s.names) n[15] = 0;
    if (CurrentRole() == Role::Host) {
        if (m.player >= sizeof(g_guest_screens) / sizeof(g_guest_screens[0])) return;
        GuestScreen& g = g_guest_screens[m.player];
        if (g.known && g.parted != (m.parted != 0)) {
            char what[48] = {};
            DescribeScreen(s, what, sizeof(what));
            if (m.parted) {
                Logf("hamlet: %s stopped following -- its game shows %s, not this one's screen",
                     PlayerName(m.player), what);
            } else {
                Logf("hamlet: %s follows the host's screen again", PlayerName(m.player));
            }
        }
        g.known = true;
        g.parted = m.parted != 0;
        g.screen = s;
        g_sent_valid = false;     // answer with the host's own screen
        return;
    }
    if (CurrentRole() != Role::Guest || CurrentGameState() != kHamlet) return;
    g_host_screens_due.push_back(s);
    // Behind the host's inputs that came before it.
    RemoteInjectMark(&OnScreenMark, g_screen_epoch);
}

bool GameMenuOpen() {
    if (!g_menu_show) return false;
    for (uintptr_t u : g_menus_up) {
        if (u) return true;
    }
    return false;
}

const char* HamletDiffersNotice() {
    if (CurrentRole() != Role::Guest || CurrentGameState() != kHamlet || !g_differs[0]) {
        return nullptr;
    }
    return "Your Hamlet may differ from the host's here. Nothing is lost: the host's save "
           "replaces it when the party embarks.";
}

const char* HamletScreenNotice() {
    static char text[320];
    if (CurrentGameState() != kHamlet || !NetPeerConnected()) return nullptr;
    if (CurrentRole() == Role::Guest) {
        if (!g_parted && g_party_differs) {
            char host[96] = {};
            DescribeParty(g_host_screen, host, sizeof(host));
            sprintf_s(text, "Your embark screen shows another party than the host's. The host's "
                            "party, the one that sets off: %s.", host);
            return text;
        }
        if (!g_parted) return nullptr;
        const Screen own = OwnScreen();
        if (own.menu) {
            sprintf_s(text, "Your game menu is open, so the host's clicks are not shown here. "
                            "Press Escape to close it.");
        } else {
            sprintf_s(text, "The host is on another screen than this game. The host's clicks "
                            "are not shown here until the host comes back to this screen.");
        }
        return text;
    }
    if (CurrentRole() != Role::Host) return nullptr;
    text[0] = 0;
    for (int p = 0; p < static_cast<int>(sizeof(g_guest_screens) / sizeof(g_guest_screens[0]));
         ++p) {
        const GuestScreen& g = g_guest_screens[p];
        if (!g.known || !g.parted) continue;
        char line[160] = {};
        const char* who = DisplayName(static_cast<uint8_t>(p));
        if (g.screen.menu) {
            sprintf_s(line, "%s has the game menu open and does not see your clicks.\n", who);
        } else if (g.screen.inside) {
            sprintf_s(line, "%s has a building open that you do not. Their Hamlet catches up "
                            "when you embark (or with FIX DESYNC).\n", who);
        } else if (g.screen.stage) {
            sprintf_s(line, "%s is still on the %s. Their Hamlet catches up when you embark "
                            "(or with FIX DESYNC).\n", who,
                      g.screen.stage == 1 ? "quest map" : "provisions");
        } else if (g_sent_valid && g_sent_screen.stage) {
            sprintf_s(line, "%s is on the town view and does not see your embark screen. Go "
                            "back to the town view (Escape) and press Embark again, and they "
                            "follow you.\n", who);
        } else {
            sprintf_s(line, "%s is on the town view and does not see your clicks. Go back to "
                            "the town view (Escape) and they follow you again.\n", who);
        }
        strcat_s(text, line);
    }
    return text[0] ? text : nullptr;
}

// DEVELOPER TEST ONLY: the test loot helper arms this while its screen is open.
void TestDismissDialogs(bool on) { g_test_dismiss_dialogs = on; }

} // namespace ddc
