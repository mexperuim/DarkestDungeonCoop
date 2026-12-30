// shared_log.cpp -- each player's co-op log, on every player's PC. See shared_log.h.
//
// One player sends a bug report and the cause is in somebody else's log: that was the
// usual case. So the logs travel over the co-op connection (already encrypted, players
// with the password only) and land beside this game's own log, one file per player.
//
//  - MASKED AT THE SOURCE, whole lines at a time, so nothing private leaves the PC and
//    no secret can be cut in half by a message boundary.
//  - GENTLE: at most 4 KB every half second, so game messages never wait behind a log.
//    A burst waits in the queue; if that overflows the oldest lines go, and it is said.
//  - The guests send to the host, which stamps whose log it is and passes it on. What
//    arrives is somebody else's text: control characters are dropped, and each player
//    has a rate limit and a size limit.
//  - A player who joins late gets the others' logs from then on; the host has them all.
#include "shared_log.h"

#include <windows.h>
#include <share.h>
#include <cstdio>
#include <cstring>
#include <string>

#include "bug_report.h"
#include "ini_gate.h"
#include "log.h"
#include "net.h"
#include "seats.h"

namespace ddc {
namespace {

constexpr size_t kQueueMax = 256u * 1024u;     // unsent lines kept
constexpr size_t kBacklogMax = 64u * 1024u;    // of those, from before anyone was connected
constexpr size_t kBatch = 4u * 1024u;
constexpr DWORD kBatchEveryMs = 500;
constexpr size_t kFileMax = 8u * 1024u * 1024u;
constexpr double kPeerBytesPerMs = 32.0;       // 32 KB/s, four times what a game sends
constexpr double kPeerBurst = 128.0 * 1024.0;

SRWLOCK g_lock = SRWLOCK_INIT;    // the queue only; never held while logging or sending
std::string g_queue;
size_t g_dropped = 0;
volatile LONG g_share = -1;       // -1: not answered yet (lines are kept, none is sent)

const char* IniPath() {
    static char ini[MAX_PATH] = {};
    if (!ini[0]) {
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
    }
    return ini;
}

// Oldest whole lines go until at most `keep` bytes are left. Caller holds g_lock.
void TrimQueue(size_t keep) {
    if (g_queue.size() <= keep) return;
    size_t cut = g_queue.find('\n', g_queue.size() - keep);
    cut = cut == std::string::npos ? g_queue.size() : cut + 1;
    g_dropped += cut;
    g_queue.erase(0, cut);
}

struct Theirs {
    FILE* f = nullptr;
    size_t size = 0;
    bool full = false, failed = false;
    bool noted_once = false;
    DWORD noted = 0;
    // the host's flood limit
    double tokens = kPeerBurst;
    bool metered = false;
    DWORD at = 0;
    bool told = false;
};
Theirs g_theirs[kMaxPlayers];

bool OpenTheirs(uint8_t player) {
    Theirs& t = g_theirs[player];
    if (t.f) return true;
    if (t.failed) return false;
    char path[MAX_PATH] = {}, prev[MAX_PATH + 8] = {}, leaf[64] = {};
    strcpy_s(path, IniPath());
    char* slash = strrchr(path, '\\');
    if (slash) slash[1] = 0;
    SharedLogLeaf(CurrentRole() == Role::Host, player, leaf, sizeof(leaf));
    strcat_s(path, leaf);
    sprintf_s(prev, "%s.prev", path);
    MoveFileExA(path, prev, MOVEFILE_REPLACE_EXISTING);   // the last run's, for a report made after it
    t.f = _fsopen(path, "wb", _SH_DENYWR);
    if (!t.f) {
        t.failed = true;
        Logf("log sharing: could not write %s -- Player %d's log is not kept here", leaf, player + 1);
        return false;
    }
    t.size = static_cast<size_t>(fprintf(
        t.f, "=== Player %d's co-op log, sent by their game (private details masked there; "
             "times are their PC's clock) ===\n", player + 1));
    Logf("log sharing: receiving Player %d's log -- kept in %s", player + 1, leaf);
    return true;
}

#ifdef DDCOOP_DEV
// [diag] test_shared_log (developer builds): 1 = log a line full of things that must be
// masked; 2 = a guest that floods the host with junk for a few seconds.
void Test() {
    static int mode = -1;
    static bool started = false;
    static DWORD since = 0;
    if (mode < 0) mode = static_cast<int>(DdcIniInt("diag", "test_shared_log", 0, IniPath()));
    if (mode < 1 || !NetPeerConnected()) return;
    if (!started) { started = true; since = GetTickCount(); }
    if (mode == 1) {
        if (GetTickCount() - since < 25000) return;   // the third player is in by then
        char pw[64] = {}, code[64] = {}, home[MAX_PATH] = {}, pc[64] = {};
        DWORD n = sizeof(pc);
        GetPrivateProfileStringA("net", "password", "", pw, sizeof(pw), IniPath());
        GetPrivateProfileStringA("net", "invite_code", "", code, sizeof(code), IniPath());
        GetEnvironmentVariableA("USERPROFILE", home, sizeof(home));
        GetComputerNameA(pc, &n);
        Logf("log sharing: TEST secrets pw=[%s] code=[%s] v4=203.0.113.7:27351 v6=2001:db8::1 v6s=fe80::1 "
             "id=76561190000000001 mail=some.one@example.com home=%s\\x pc=%s time=12:34:56.789 "
             "names=%s name=Raid::MoveToArea own=127.0.0.1 END", pw, code, home, pc, MaskTestLine().c_str());
        mode = CurrentRole() == Role::Host ? 3 : 0;
    } else if (mode == 3) {                      // ...and later a bug report with all of it
        if (GetTickCount() - since < 45000) return;
        mode = 0;
        char zip[MAX_PATH] = {};
        Logf("log sharing: TEST bug report %s", SaveBugReport(zip, sizeof(zip)) ? "saved" : "FAILED");
    } else if (CurrentRole() == Role::Guest) {
        if (GetTickCount() - since > 4000) {
            Logf("log sharing: TEST flood over");
            mode = 0;
            return;
        }
        static char junk[60000];
        memset(junk, 'X', sizeof(junk));
        memcpy(junk, "\x1b[2J\x07\x00<junk>\r\n", 16);
        SendSharedLog(0, junk, sizeof(junk));   // and claims to be the host
    }
}
#endif

} // namespace

void SharedLogLeaf(bool host_role, uint8_t player, char* out, size_t cap) {
    sprintf_s(out, cap, "ddcoop-shared-%s-player%d.log", host_role ? "host" : "guest", player + 1);
}

void SharedLogLine(const char* ts, const char* text) {
    if (!g_share) return;
    AcquireSRWLockExclusive(&g_lock);
    g_queue += '[';
    g_queue += ts;
    g_queue += "] ";
    g_queue += text;
    g_queue += '\n';
    if (g_queue.size() > kQueueMax) TrimQueue(kQueueMax * 3 / 4);
    ReleaseSRWLockExclusive(&g_lock);
}

void PollSharedLogs() {
    static bool loaded = false, was_connected = false;
    static DWORD last = 0;
    if (!loaded) {
        loaded = true;
        const UINT v = DdcIniInt("log", "share", 9, IniPath());
        InterlockedExchange(&g_share, v == 0 ? 0 : v == 1 ? 1 : -1);
    }
    const bool connected = NetPeerConnected();
    const bool arrived = connected && !was_connected;
    was_connected = connected;
    if (!connected) return;
#ifdef DDCOOP_DEV
    Test();
#endif
    if (arrived) {
        AcquireSRWLockExclusive(&g_lock);
        if (!g_share) { g_queue.clear(); g_dropped = 0; }
        else TrimQueue(kBacklogMax);
        ReleaseSRWLockExclusive(&g_lock);
        if (!g_share) {
            static const char kOff[] = "(this player's game does not share its log)\n";
            SendSharedLog(NetMyPlayer(), kOff, sizeof(kOff) - 1);
        }
    }
    if (g_share != 1) return;
    const DWORD now = GetTickCount();
    if (now - last < kBatchEveryMs) return;
    last = now;

    std::string out;
    AcquireSRWLockExclusive(&g_lock);
    size_t take = g_queue.size();
    if (take > kBatch) {                         // whole lines, at least one
        const size_t end = g_queue.rfind('\n', kBatch);
        take = (end != std::string::npos ? end : g_queue.find('\n')) + 1;
    }
    out.assign(g_queue, 0, take);
    g_queue.erase(0, take);
    const size_t dropped = g_dropped;
    g_dropped = 0;
    ReleaseSRWLockExclusive(&g_lock);
    if (out.empty()) return;
    MaskPrivate(&out);
    if (dropped) {
        char note[96];
        sprintf_s(note, "(%zu bytes of older log lines were not sent)\n", dropped);
        out.insert(0, note);
    }
    if (out.size() > kSharedLogMax) out.resize(kSharedLogMax);
    SendSharedLog(NetMyPlayer(), out.data(), out.size());
}

bool SharedLogWithinLimit(uint8_t player, size_t len) {
    if (player >= kMaxPlayers) return false;
    Theirs& t = g_theirs[player];
    const DWORD now = GetTickCount();
    if (t.metered) t.tokens += static_cast<double>(now - t.at) * kPeerBytesPerMs;
    t.metered = true;
    t.at = now;
    if (t.tokens > kPeerBurst) t.tokens = kPeerBurst;
    if (t.tokens >= static_cast<double>(len)) {
        t.tokens -= static_cast<double>(len);
        return true;
    }
    if (!t.told) {
        t.told = true;
        Logf("log sharing: Player %d's game sends far more log than it should -- the excess is "
             "dropped", player + 1);
    }
    return false;
}

void OnPeerSharedLog(uint8_t player, const char* text, size_t len) {
    if (player >= kMaxPlayers || player == NetMyPlayer() || !len || !OpenTheirs(player)) return;
    Theirs& t = g_theirs[player];
    if (t.full) return;
    std::string clean;
    clean.reserve(len + 64);
    const DWORD now = GetTickCount();
    if (!t.noted_once || now - t.noted > 60000) {   // to line the PCs' clocks up
        t.noted_once = true;
        t.noted = now;
        SYSTEMTIME st;
        GetLocalTime(&st);
        char at[64];
        sprintf_s(at, "--- received at %02d:%02d:%02d on this PC ---\n", st.wHour, st.wMinute, st.wSecond);
        clean += at;
    }
    for (size_t i = 0; i < len; ++i) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == '\n' || c == '\t' || (c >= 0x20 && c != 0x7F)) clean += static_cast<char>(c);
    }
    if (clean.back() != '\n') clean += '\n';
    if (t.size + clean.size() > kFileMax) {
        t.full = true;
        clean = "--- this log reached its size limit; the rest is not kept ---\n";
    }
    fwrite(clean.data(), 1, clean.size(), t.f);
    fflush(t.f);
    t.size += clean.size();
}

bool LogSharingOn() { return g_share == 1; }
bool LogSharingAsk() { return g_share < 0 && NetPeerConnected(); }

void SetLogSharing(bool on) {
    if (g_share == (on ? 1 : 0)) return;
    WritePrivateProfileStringA("log", "share", on ? "1" : "0", IniPath());
    if (!on) {
        InterlockedExchange(&g_share, 0);
        AcquireSRWLockExclusive(&g_lock);
        g_queue.clear();
        g_dropped = 0;
        ReleaseSRWLockExclusive(&g_lock);
        static const char kOff[] = "(this player's game does not share its log)\n";
        if (NetPeerConnected()) SendSharedLog(NetMyPlayer(), kOff, sizeof(kOff) - 1);
    } else {
        InterlockedExchange(&g_share, 1);
    }
    Logf("log sharing: %s", on ? "on -- the other players' games get this log, private details masked"
                               : "off -- this log stays on this PC");
}

} // namespace ddc
