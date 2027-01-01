// net.cpp -- the co-op transport.
//
// TCP. The first version was UDP, and that was the wrong call for this game.
// The justification given at the time -- "small, idempotent-ish messages, no
// connection state to babysit inside a game loop" -- does not survive contact
// with what this protocol actually needs:
//
//   * Latency is irrelevant. Darkest Dungeon is turn-based and the turn gate
//     already blocks ~900-1100ms every turn waiting for the other player.
//     Optimising away milliseconds optimises something that is not a constraint.
//   * Reliability is the whole game. A dropped action is not a dropped frame; it
//     is a gate timeout, a fallback to the local AI, and a permanently wrong
//     battle, because nothing reconciles afterwards.
//   * Sequence numbers and stale-action dropping had to be built anyway, which
//     is a partial re-implementation of what TCP provides for free.
//   * Most of all: UDP has no concept of "connected", so there is no liveness
//     signal, and a timeout becomes the only way to notice a dead peer. That is
//     precisely why the gate needs a timeout at all -- and a gate timeout is the
//     single most damaging failure this mod has. With a stream socket, a dropped
//     peer is directly observable and the gate can wait as long as it needs to.
//
//
// Still entirely non-blocking and polled from the frame tick: connect, accept
// and recv are all issued on non-blocking sockets, so a missing or slow peer
// costs the game nothing. That property mattered under UDP and matters more now,
// because a stream socket has states a datagram socket does not.
//
// FRAMING. TCP is a byte stream, not a sequence of messages: one recv can return
// half a message, or three of them. Every message is therefore length-prefixed
// by its existing MsgHeader, and reassembled through a buffer here. Reading a
// struct straight out of whatever recv happened to return would work in testing
// on loopback and fail on a real network.

#include "append.h"
#include "net.h"

#include <utility>
#include <vector>
#include <cstdlib>
#include "guid_map.h"
#include "tile_fight.h"
#include "trinket_sync.h"
#include "save_transfer.h"
#include "resync.h"
#include "effect_sync.h"
#include "ini_gate.h"
#include "player_key.h"
#include "player_places.h"
#include "seats.h"
#include "initiative_sync.h"
#include "resolve_sync.h"
#include "item_sync.h"
#include "skill_select.h"
#include "shared_log.h"
#include "camp_ask.h"
#include "prop_ask.h"
#include "camp_probe.h"
#include "hamlet_cursors.h"
#include "player_names.h"
#include "hamlet_mirror.h"
#include "net_auth.h"
#include "retreat_probe.h"
#include "wave_sync.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <cstdio>
#include <cstring>

#include "action.h"
#include "desync.h"
#include "join.h"
#include "log.h"
#include "movement.h"
#include "mod_check.h"
#include "game_version.h"
#include "version.h"
#include "battle_probe.h"
#include "dlc_check.h"
#include "coop_slots.h"
#include "steam_link.h"
#include "turn_dice_sync.h"
#include "load_memory.h"

#pragma comment(lib, "ws2_32.lib")

namespace ddc {
namespace {

// Bumped when the peer a wait may be asking goes away (see NetPeerGeneration).
unsigned g_peer_generation = 0;
// Bumped on every new connection, for parts that greet each newcomer.
unsigned g_connect_count = 0;
// A small queue: moves are rare and resolve within a turn or two.
struct PendingMove { uint32_t guid; int32_t amount; bool used; };
PendingMove g_moves[16] = {};

// A STAR, with the host as the hub. The host holds one Peer per guest (slot i is
// player i+1); a guest holds one, the host, in slot 0. Guests never talk to each
// other: the host relays what one guest decided to the rest (DrainBuffer).
constexpr int kMaxPeers = 7;   // guests: players 1..7 (seats.h kMaxPlayers - 1)
struct Peer {
    SOCKET s = INVALID_SOCKET;
    bool connected = false;
    bool connect_pending = false;      // guest: a connect() in flight
    // Reassembly buffer. A message is only dispatched once all of it has
    // arrived. Big enough for the largest message the 16-bit header can
    // describe: save files travel in 32 KB pieces.
    char rx[65536 + 64];
    int rx_used = 0;
    // Bytes the socket has not taken yet. A message is never cut: whatever does
    // not fit in the send buffer waits here for the next poll. The old code
    // dropped the rest of a message after its first part had gone out, which
    // left the other side reading garbage from then on.
    std::vector<char> tx;
    // DEVELOPER TEST ONLY ([diag] test_lag_ms): messages held back as if they were
    // still on a slow wire. `lag_due[i]` is when the message ending at byte
    // `lag_end[i]` of `lag` may go into `tx`. Empty unless the switch is on.
    std::vector<char> lag;
    std::vector<DWORD> lag_due;
    std::vector<size_t> lag_end;
    // The last position this peer reported.
    GameStateMsg state{};
    bool have_state = false;
    // Messages to and from this peer on this connection, state reports excluded
    // (GameStateMsg.sent / .received).
    uint32_t tx_msgs = 0;
    uint32_t rx_msgs = 0;
    char version[24] = "";             // its DDCOOP_VERSION
    // PING METER: round trip of the last Pong, smoothed; when the last Ping went.
    int ping_ms = -1;
    // Reports from it that said "in a battle", counted as they ARRIVE: two reports
    // landing in one frame must not hide that it was in a fight.
    uint32_t battle_reports = 0;
    DWORD ping_sent_at = 0;
    // THE PASSWORD HANDSHAKE (net_auth.h). auth: 0 = waiting for its nonce, 1 =
    // waiting for its proof, 2 = proved both ways, every message sealed. Nothing
    // of the game crosses before 2, in either direction.
    int auth = 0;
    // This link belongs to a player: host, once the guest has said who it is and has its
    // number (SeatGuest); guest, once the host has proved the password.
    bool seated = false;
    // Host: somebody new, and every place is taken. Told so; the guest closes the link itself.
    bool refused = false;
    uint8_t my_nonce[32] = {};
    uint8_t their_nonce[32] = {};
    uint8_t key[32] = {};          // the secret's key this link proved (password, or the Steam invite code)
    bool have_salt = false;        // guest: the host's salt arrived ("DDS1")
    uint16_t src_port = 0;         // host: the connection's source port (127.0.0.1 + a Steam link's port = through Steam)
    int secret = 0;                // host: which secret it proved (kSecretPassword / kSecretInvite)
    AuthCipher cipher;
    char ip[64] = "";
    // Raw bytes off the socket: sealed records, opened one by one into rx.
    char wire[sizeof(rx) + kAuthOverhead];
    int wire_used = 0;
};
Peer g_peers[kMaxPeers];

// A peer the game talks to: connected, past the password, and a known player.
bool Live(const Peer& p) { return p.connected && p.auth == 2 && p.seated; }

// The two handshake records, in the clear (they carry nothing secret).
struct AuthHelloMsg {
    char    magic[4];        // "DDA1"
    uint8_t protocol;        // kProtocolVersion
    uint8_t role;            // 1 host, 2 guest
    uint8_t pad[2];
    uint8_t nonce[32];
};
struct AuthProofMsg {
    char    magic[4];        // "DDA2"
    uint8_t proof[32];
};
// Host -> guest, right after the host's hello: the salt the keys are derived with (random per host
// run; it was one fixed string until 2026-12-09). Same size as a proof, inside the handshake's limits.
struct AuthSaltMsg {
    char    magic[4];        // "DDS1"
    uint8_t salt[32];
};
static_assert(sizeof(AuthSaltMsg) == sizeof(AuthProofMsg), "the handshake's record size limits");
constexpr size_t kTxLimit = static_cast<size_t>(64) << 20;

// Which peers a send goes to: one bit per slot. Everything is for everyone
// unless a sender narrows it (NetSetSendMask) -- a campaign for one newcomer, a
// release request for one unit's owner.
uint8_t g_send_mask = 0xFF;
// Host: the guests the next campaign transfer is for (NetAddCampaignTarget).
uint8_t g_campaign_mask = 0;
// The slot whose message is being handled (or who just connected), or -1.
int g_cur_peer = -1;
// Guest: my player number, from the host's PlayerAssign.
uint8_t g_my_player = 1;

// Guest: the host has no free place for somebody new (kNoPlace).
bool g_no_place = false;
constexpr uint8_t kNoPlace = 0xFF;    // PlayerAssignMsg.player

SOCKET g_listen = INVALID_SOCKET;   // host only
Role g_role = Role::None;
bool g_wsa_started = false;
sockaddr_in g_host_addr{};
bool g_manual_off = false;       // Disconnect pressed: no automatic retry
char g_mismatch[240] = "";       // why the two sides cannot play together
char g_host_error[240] = "";     // why this host cannot listen, for the panel
char g_auth_error[240] = "";     // why the password handshake failed, for the panel
// Host: turn a mismatched guest away quietly for a few seconds -- per address. It was one global
// lock (security review 2026-12-09): a stranger sending 4 bytes every 5 s kept everybody out.
struct RejectEntry { char ip[64]; DWORD until; };
RejectEntry g_reject[8] = {};
void RejectIp(const char* ip, DWORD ms) {
    int slot = 0;
    for (int i = 0; i < 8; ++i) {
        if (!strcmp(g_reject[i].ip, ip)) { slot = i; break; }
        if (g_reject[i].until < g_reject[slot].until) slot = i;    // else the oldest
    }
    strcpy_s(g_reject[slot].ip, ip);
    g_reject[slot].until = GetTickCount() + ms;
}
bool IpRejected(const char* ip) {
    for (const auto& r : g_reject)
        if (r.ip[0] && !strcmp(r.ip, ip) && GetTickCount() < r.until) return true;
    return false;
}
char g_target_ip[64] = "127.0.0.1";
int g_target_port = 27351;

uint32_t g_received_seed = 0;
unsigned long g_sent = 0;
unsigned long g_received = 0;

bool AnyConnected() {
    for (const Peer& p : g_peers) if (Live(p)) return true;
    return false;
}

uint8_t SlotPlayer(int slot) {
    return CurrentRole() == Role::Host ? static_cast<uint8_t>(slot + 1) : 0;
}

// Security review 2026-12-09: the host relayed and played a guest's Action / RankMove for ANY unit -- one guest could
// play another player's hero or monster, and the other games played it too. The host owns the seat table: a guest's
// move is taken only for a unit whose recorded seat is that guest's player. Each refusal is logged (once per unit).
// WHAT A GUEST MAY SEND THE HOST (security review 2026-12-09). Most messages only ever travel host ->
// guests (the campaign, positions, camp, rolls, supplies...); the host used to take every type from a
// guest too, so a modified guest could feed the host a campaign, rolls or party state. Anything not
// listed here is refused on the host and logged once per type. A developer build also checks the
// other end: a guest that SENDS a type not listed says so in its log (the tests would show a miss).
bool GuestMaySend(MsgType t) {
    switch (t) {
    case MsgType::Hello: case MsgType::Action: case MsgType::RankMove: case MsgType::GameState:
    case MsgType::ModList: case MsgType::ItemUse: case MsgType::ResyncRequest:
    case MsgType::DlcMissing: case MsgType::SeatRequest: case MsgType::Ping: case MsgType::Pong:
    case MsgType::Cursor: case MsgType::PlayerName: case MsgType::HamletScreen:
    case MsgType::SharedLog: case MsgType::CampAsk: case MsgType::PropAsk: case MsgType::PlayerKey:
        return true;
    default:
        return false;
    }
}

bool GuestMayMoveUnit(MsgType t, const char* body, uint32_t len, uint8_t player) {
    unsigned guid = 0;
    if (t == MsgType::Action) {
        if (len < offsetof(ActionMsg, actor_guid) + sizeof(uint32_t)) return true;   // Handle rejects it
        memcpy(&guid, body + offsetof(ActionMsg, actor_guid), sizeof(guid));
    } else if (t == MsgType::RankMove) {
        if (len < sizeof(RankMoveMsg)) return true;                                    // Handle rejects it
        memcpy(&guid, body + offsetof(RankMoveMsg, guid), sizeof(guid));
    } else {
        return true;
    }
    const uint8_t seat = SeatOfWireGuid(guid);
    if (seat == player) return true;
    static unsigned told_guid = 0;
    static uint8_t told_player = 0xFF;
    if (told_guid != guid || told_player != player) {
        told_guid = guid;
        told_player = player;
        char who[64];
        strcpy_s(who, PlayerName(player));   // PlayerName may reuse one buffer
        Logf("net: REFUSED a %s from %s for unit %u -- that unit is %s's, not theirs",
             t == MsgType::Action ? "move" : "rank move", who, guid,
             seat == kNoSeat ? "nobody" : seat == kGameSeat ? "the game" : PlayerName(seat));
    }
    return false;
}

// THE SEND QUEUE IS SHARED BY TWO THREADS. Messages are queued from wherever the
// game calls one of the mod's hooks -- and while a campaign loads, the game runs
// its loader on a thread of its own (the host reports the first area it enters
// from there) while the main thread goes on polling the connection. Two threads
// in one std::vector: on 2026-10-10 the host died at dungeon start inside a
// memmove that ran off the end of the queue (dbghelp.dll+0xC0474, a shift-down
// of 8 bytes with a length gone negative). One lock around every touch of a
// peer's queue; it is held only for the copy and the non-blocking send, never
// across a handler or a call back into the game.
struct TxLock {
    CRITICAL_SECTION cs;
    TxLock() { InitializeCriticalSection(&cs); }
};
TxLock g_tx_lock;
struct TxGuard {
    TxGuard() { EnterCriticalSection(&g_tx_lock.cs); }
    ~TxGuard() { LeaveCriticalSection(&g_tx_lock.cs); }
};

void SetNonBlocking(SOCKET s) {
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
}

void ClosePeer(Peer& p) {
    TxGuard guard;
    if (p.s != INVALID_SOCKET) { closesocket(p.s); p.s = INVALID_SOCKET; }
    p.connected = false;
    p.connect_pending = false;
    p.rx_used = 0;
    p.tx.clear();
    p.lag.clear();
    p.lag_due.clear();
    p.lag_end.clear();
    p.tx_msgs = 0;
    p.rx_msgs = 0;
    p.ping_ms = -1;
    p.ping_sent_at = 0;
    p.auth = 0;
    p.seated = false;
    p.refused = false;
    p.wire_used = 0;
    AuthCipherStop(&p.cipher);
}

// State reports and pings are not part of the conversation the link counts
// (GameStateMsg.sent / .received): a ping on the wire must never make a link look
// busy to the stall checks (NetLinkQuiet).
bool CountedMsg(uint8_t type) {
    const MsgType t = static_cast<MsgType>(type);
    return t != MsgType::GameState && t != MsgType::Ping && t != MsgType::Pong &&
           t != MsgType::Cursor && t != MsgType::SharedLog && t != MsgType::PlayerKey;
}

// DEVELOPER TEST ONLY: every message this machine sends waits `g_test_lag_ms`
// (plus up to `g_test_jitter_ms`, never overtaking the one before) before it goes
// to the socket -- a two-PC connection on one PC. Every test until 2026-10-22 ran
// at zero latency; players on real connections reported freezes and resyncs that
// no harness run showed. Order is kept, as TCP keeps it.
int g_test_lag_ms = 0;
int g_test_jitter_ms = 0;

// Moves every held message whose time has come into the send queue. Caller holds
// the tx lock.
void ReleaseLagged(Peer& p) {
    if (p.lag_due.empty()) return;
    const DWORD now = GetTickCount();
    size_t n = 0;
    while (n < p.lag_due.size() && static_cast<int>(now - p.lag_due[n]) >= 0) ++n;
    if (!n) return;
    const size_t bytes = p.lag_end[n - 1];
    p.tx.insert(p.tx.end(), p.lag.begin(), p.lag.begin() + static_cast<ptrdiff_t>(bytes));
    p.lag.erase(p.lag.begin(), p.lag.begin() + static_cast<ptrdiff_t>(bytes));
    p.lag_due.erase(p.lag_due.begin(), p.lag_due.begin() + static_cast<ptrdiff_t>(n));
    p.lag_end.erase(p.lag_end.begin(), p.lag_end.begin() + static_cast<ptrdiff_t>(n));
    for (size_t& e : p.lag_end) e -= bytes;
}

// NOT A CONNECTION FLOOD. A refused dial fails within a frame, and
// the next frame dialled again: up to ~30 attempts a second at a host that was
// not up yet, or that kept turning this game away (a version mismatch, a full
// game) -- the pattern firewalls and routers block as a flood. Each failure now
// waits before the next try, 1 s doubling to 15 s; the wait starts over once the
// host has accepted this game as a player (PlayerAssign). A rate limit on
// retries, not a decision about the game.
DWORD g_next_dial = 0;
DWORD g_dial_backoff = 0;
bool g_accepted = false;            // this connection got its PlayerAssign

void DialFailed(const char* why) {
    g_dial_backoff = g_dial_backoff ? (g_dial_backoff * 2 > 15000 ? 15000 : g_dial_backoff * 2) : 1000;
    g_next_dial = GetTickCount() + g_dial_backoff;
    static DWORD said = 0;
    if (said != g_dial_backoff) {
        said = g_dial_backoff;
        Logf("net: %s -- trying again in %lu s", why, g_dial_backoff / 1000);
    }
}

unsigned g_drop_count = 0;

void DropPeer(Peer& p, const char* why) {
    const bool was = Live(p);
    if (was) ++g_drop_count;
    const bool tcp = p.connected;
    ClosePeer(p);
    if (CurrentRole() == Role::Host && !was) {
        if (tcp) Logf("net: a connection from %s closed before it was let in (%s)", p.ip, why);
        return;
    }
    if (CurrentRole() == Role::Host) {
        // A guest that is gone is not in a fight or anywhere else.
        p.have_state = false;
        // Whatever was waiting on it can stop: it will never answer.
        if (was) ++g_peer_generation;
        Logf("net: %s lost (%s)", PlayerName(SlotPlayer(static_cast<int>(&p - g_peers))), why);
        NamesOnPlayerLeft(SlotPlayer(static_cast<int>(&p - g_peers)));
    } else {
        Logf("net: peer lost (%s)", why);
        // Turned away before the host took this game in: wait before asking again.
        if (!g_accepted && !g_manual_off) {
            DialFailed("the host closed the connection before accepting this game");
        }
        g_accepted = false;
    }
}

void FlushTx(Peer& p) {
    TxGuard guard;
    ReleaseLagged(p);
    size_t done = 0;
    while (done < p.tx.size()) {
        const size_t left = p.tx.size() - done;
        const int chunk = static_cast<int>(left > (1u << 20) ? (1u << 20) : left);
        const int n = send(p.s, p.tx.data() + done, chunk, 0);
        if (n == SOCKET_ERROR) {
            if (WSAGetLastError() == WSAEWOULDBLOCK) break;
            DropPeer(p, "send failed");
            return;
        }
        done += static_cast<size_t>(n);
    }
    if (done) p.tx.erase(p.tx.begin(), p.tx.begin() + static_cast<ptrdiff_t>(done));
}

// TRAFFIC METER: what this machine sends, by message type, written
// to the log once a minute while connected -- so a bug report shows whether
// anything floods the connection, instead of us guessing.
uint32_t g_tx_count[256] = {};
uint32_t g_tx_bytes[256] = {};

bool SendRawTo(Peer& p, const void* data, int len) {
#ifdef DDCOOP_DEV
    if (CurrentRole() == Role::Guest && len >= static_cast<int>(sizeof(MsgHeader))) {
        const uint8_t type = static_cast<const MsgHeader*>(data)->type;
        static uint8_t told[256] = {};
        if (!GuestMaySend(static_cast<MsgType>(type)) && !told[type]) {
            told[type] = 1;
            Logf("net: DEVELOPER CHECK -- this guest sent a message of type %u, which the host "
                 "refuses (add it to GuestMaySend if guests really need it)", type);
        }
    }
#endif
    TxGuard guard;
    {
        // Said once, so the log shows whether the second thread is real here.
        static DWORD first_thread = 0;
        static bool said = false;
        const DWORD me = GetCurrentThreadId();
        if (!first_thread) first_thread = me;
        if (me != first_thread && !said) {
            said = true;
            Logf("net: a message was queued from a second thread (%lu, the first was %lu) -- "
                 "the send queue is locked for exactly this", me, first_thread);
        }
    }
    // Not Live: who a guest is, and that there is no place for it, are said before it has a seat.
    if (p.s == INVALID_SOCKET || !p.connected || p.auth != 2) return false;
    if (len >= static_cast<int>(sizeof(MsgHeader))) {
        const uint8_t type = static_cast<const uint8_t*>(data)[0];
        ++g_tx_count[type];
        g_tx_bytes[type] += static_cast<uint32_t>(len);
    }
    if (p.tx.size() + static_cast<size_t>(len) > kTxLimit) {
        DropPeer(p, "send queue over its limit");
        return false;
    }
    const char* plain = static_cast<const char*>(data);
    // Sealed here, under the send lock, so the counters go out in order whatever
    // thread queued the message.
    std::vector<char> sealed;
    if (!AuthSeal(&p.cipher, plain, len, &sealed)) {
        DropPeer(p, "could not encrypt a message");
        return false;
    }
    const char* d = sealed.data();
    const int wire_len = static_cast<int>(sealed.size());
    if (g_test_lag_ms > 0) {
        DWORD due = GetTickCount() + static_cast<DWORD>(g_test_lag_ms);
        if (g_test_jitter_ms > 0) due += static_cast<DWORD>(rand() % (g_test_jitter_ms + 1));
        if (!p.lag_due.empty() && static_cast<int>(due - p.lag_due.back()) < 0) {
            due = p.lag_due.back();
        }
        p.lag.insert(p.lag.end(), d, d + wire_len);
        p.lag_due.push_back(due);
        p.lag_end.push_back(p.lag.size());
    } else {
        p.tx.insert(p.tx.end(), d, d + wire_len);
    }
    // Every send is one whole message, header first.
    if (len > 0 && CountedMsg(static_cast<uint8_t>(plain[0]))) {
        ++p.tx_msgs;
    }
    FlushTx(p);
    return p.connected;
}

// To every connected peer the send mask allows. True if any took it.
bool SendRaw(const void* data, int len) {
    bool any = false;
    for (int i = 0; i < kMaxPeers; ++i) {
        if (!(g_send_mask & (1u << i)) || !Live(g_peers[i])) continue;
        if (SendRawTo(g_peers[i], data, len)) any = true;
    }
    if (any) ++g_sent;
    return any;
}

template <typename T>
bool SendMsg(MsgType type, const T& payload) {
    char buf[sizeof(MsgHeader) + sizeof(T)];
    MsgHeader h{static_cast<uint8_t>(type), kProtocolVersion,
                static_cast<uint16_t>(sizeof(T))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &payload, sizeof(T));
    return SendRaw(buf, sizeof(buf));
}

bool SendHeaderOnly(MsgType type) {
    MsgHeader h{static_cast<uint8_t>(type), kProtocolVersion, 0};
    return SendRaw(&h, sizeof(h));
}

bool SendHello(Peer& p) {
    HelloMsg m{};
    strncpy_s(m.mod_version, sizeof(m.mod_version), DDCOOP_VERSION, _TRUNCATE);
    m.protocol = kProtocolVersion;
    m.game_stamp = GameBuildStamp();
    m.game_image = GameBuildImageSize();
    char buf[sizeof(MsgHeader) + sizeof(HelloMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::Hello), kProtocolVersion,
                static_cast<uint16_t>(sizeof(HelloMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    return SendRawTo(p, buf, sizeof(buf));
}

// Host -> one guest, right after Hello: which player it is. Not in Hello,
// whose layout must never change.
void SendPlayerAssign(Peer& p, uint8_t player) {
    PlayerAssignMsg m{};
    m.player = player;
    char buf[sizeof(MsgHeader) + sizeof(PlayerAssignMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::PlayerAssign), kProtocolVersion,
                static_cast<uint16_t>(sizeof(PlayerAssignMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    SendRawTo(p, buf, sizeof(buf));
}

// Read whatever protocol version the header claims: this is how two different
// versions of the mod find out they are different. Older versions sent a Hello
// with no payload at all, which is itself the answer. Returns false if the
// connection was dropped.
bool HandleHello(Peer& p, const MsgHeader& h, const char* payload, int len) {
    char* g_peer_version = p.version;
    const char* other = CurrentRole() == Role::Host ? "guest" : "host";
    HelloMsg m{};
    const bool full = len >= static_cast<int>(sizeof(HelloMsg));
    if (full) {
        memcpy(&m, payload, sizeof(m));
        m.mod_version[sizeof(m.mod_version) - 1] = 0;
        for (char* c = m.mod_version; *c; ++c) {
            if (*c < 0x20 || *c > 0x7E) *c = '?';
        }
        strcpy_s(p.version, sizeof(p.version), m.mod_version);
    } else {
        strcpy_s(p.version, sizeof(p.version), "0.4 or older");   // Hello had no payload before 0.5
    }

    char text[240] = {};
    if (!full || h.version != kProtocolVersion || m.protocol != kProtocolVersion) {
        sprintf_s(text, sizeof(text),
                  "The %s has DD Co-op %s and you have %s. Both players need the same "
                  "version of the mod.", other, g_peer_version, DDCOOP_VERSION);
    } else if (m.game_stamp != GameBuildStamp() || m.game_image != GameBuildImageSize()) {
        sprintf_s(text, sizeof(text),
                  "The %s's Darkest Dungeon is a different version of the game (%08X-%08X; "
                  "yours is %08X-%08X). Both players need the same game version.",
                  other, m.game_stamp, m.game_image, GameBuildStamp(), GameBuildImageSize());
    }
    if (text[0]) {
        if (strcmp(text, g_mismatch) != 0) {
            Logf("net: VERSION MISMATCH (their protocol v%u, ours v%u) -- %s Disconnecting.",
                 full ? m.protocol : h.version, kProtocolVersion, text);
        }
        strcpy_s(g_mismatch, text);
        DropPeer(p, "version mismatch");
        // Retrying cannot fix it: the guest stops dialling, the host turns the
        // same guest away quietly for a few seconds rather than logging a loop.
        if (CurrentRole() == Role::Guest) g_manual_off = true;
        else RejectIp(p.ip, 5000);
        return false;
    }
    g_mismatch[0] = 0;
    Logf("net: HELLO from %s -- DD Co-op %s, protocol v%u, same game build",
         CurrentRole() == Role::Host ? PlayerName(SlotPlayer(static_cast<int>(&p - g_peers)))
                                     : "the host",
         g_peer_version, m.protocol);
    return true;
}

void Handle(const MsgHeader& h, const char* payload, int payload_len) {
    switch (static_cast<MsgType>(h.type)) {
    case MsgType::Hello:
        Logf("net: HELLO from peer");
        break;

    case MsgType::BattleSeed:
        if (payload_len >= 4) {
            memcpy(&g_received_seed, payload, 4);
            Logf("net: BATTLE SEED from host = %u", g_received_seed);
        }
        break;

    case MsgType::Action: {
        if (payload_len < static_cast<int>(ActionMsgBytes(0))) {
            Logf("net: ACTION too short (%d bytes)", payload_len);
            break;
        }
        ActionMsg a{};
        const size_t n = (payload_len > static_cast<int>(sizeof(a)))
            ? sizeof(a) : static_cast<size_t>(payload_len);
        memcpy(&a, payload, n);
        if (a.target_count > kMaxTargets) a.target_count = kMaxTargets;
        // Four ranks a side: no move is longer than 3 (the engine's move takes whatever it is given).
        if (a.move_ranks > 3 || a.move_ranks < -3) {
            Logf("net: ACTION with a move of %d ranks -- refused (a side has four ranks)",
                 static_cast<int>(a.move_ranks));
            break;
        }

        // KEPT IN THE SENDER'S NUMBERING until the decision is played (action.cpp
        // translates then). Translated here, an action that arrived before this
        // game had paired a new fight's monsters with the host's kept the host's raw
        // number: guest2 hit another Farmhand and the snapshot "corrected" two HPs
        // (2026-10-23, a Farmstead wave: arrived 38.54, paired 39.66, played 39.99).

        char tg[128] = {};
        int w = 0;
        for (int k = 0; k < a.target_count; ++k) {
            w = AppendF(tg, sizeof(tg), w, "%s%u",
                          k ? "," : "", a.targets[k]);
        }
        Logf("net: ACTION seq=%u kind=%u guid=%u skillId=%d move=%d targets=[%s] rank=%u "
             "(the sender's numbering)",
             a.seq, a.kind, a.actor_guid, a.skill_id, static_cast<int>(a.move_ranks),
             a.target_count ? tg : "", a.target_rank);
        OnRemoteAction(a);
        break;
    }

    case MsgType::StateSnapshot:
        OnRemoteSnapshot(payload, payload_len);
        break;

    case MsgType::GuidMap: {
        // Host -> guest only (security review 2026-12-09: on the host a guest's map started
        // translating the host's own unit numbers -- hits landed on the wrong units for everyone).
        if (CurrentRole() != Role::Guest) break;
        if (payload_len < static_cast<int>(sizeof(GuidMapMsg))) break;
        GuidMapMsg m{};
        memcpy(&m, payload, sizeof(m));
        GuidMapOnWire(m);
        break;
    }

    case MsgType::BattleStart:
        // Retired 2026-12-06 with guest_follow.cpp (restarting a guest into the
        // host's fight; guests follow by save transfer). Nothing sends it now.
        break;

    case MsgType::RankMove: {
        if (payload_len < static_cast<int>(sizeof(RankMoveMsg))) break;
        RankMoveMsg m{};
        memcpy(&m, payload, sizeof(m));
        if (m.amount > 3 || m.amount < -3) {
            Logf("net: a rank move of %d ranks -- refused (a side has four ranks)", m.amount);
            break;
        }
        // The sender's numbering, translated when the move is used (TakeRemoteRankMove)
        // -- translated here, a move that came before a new monster was paired named
        // another creature (the Action bug of 2026-10-23).
        // Already queued: one move per unit until it is played (this check was a `break` that only
        // left its own loop, so repeats filled the queue -- security review 2026-12-09).
        bool queued = false;
        for (const auto& p : g_moves) {
            if (!p.used && p.guid == m.guid) queued = true;
        }
        if (queued) break;
        for (auto& p : g_moves) {
            if (p.used || p.guid == 0) {
                p.guid = m.guid;
                p.amount = m.amount;
                p.used = false;
                break;
            }
        }
        Logf("net: peer moved guid=%u (the sender's numbering) by %d rank(s)", m.guid, m.amount);
        break;
    }
    case MsgType::AreaTiles: {
        if (payload_len < static_cast<int>(sizeof(AreaTilesMsg))) break;
        AreaTilesMsg m{};
        memcpy(&m, payload, sizeof(m));
        m.name[sizeof(m.name) - 1] = 0;
        OnPeerAreaTiles(m);
        break;
    }
    case MsgType::AreaMove: {
        if (payload_len < static_cast<int>(sizeof(AreaMoveMsg))) break;
        AreaMoveMsg m{};
        memcpy(&m, payload, sizeof(m));
        m.name[sizeof(m.name) - 1] = 0;   // the wire is not trusted to terminate
        OnPeerAreaMove(m.name, m.index);
        break;
    }
    case MsgType::SaveBegin: {
        if (payload_len < static_cast<int>(sizeof(SaveBeginMsg))) break;
        SaveBeginMsg m{};
        memcpy(&m, payload, sizeof(m));
        Logf("net: host is sending its campaign (%u file(s))", m.file_count);
        OnSaveBegin(m);
        break;
    }
    case MsgType::SaveChunk: {
        if (payload_len < static_cast<int>(sizeof(SaveChunkHeader))) break;
        SaveChunkHeader c{};
        memcpy(&c, payload, sizeof(c));
        OnSaveChunk(c, static_cast<const char*>(payload) + sizeof(c),
                    payload_len - static_cast<int>(sizeof(c)));
        break;
    }
    case MsgType::SaveEnd: {
        if (payload_len < static_cast<int>(sizeof(SaveEndMsg))) break;
        SaveEndMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnSaveEnd(m);
        break;
    }
    case MsgType::PartyState: {
        if (payload_len < static_cast<int>(sizeof(PartyStateMsg))) break;
        PartyStateMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerPartyState(m);
        break;
    }
    case MsgType::ItemUse: {
        if (payload_len < static_cast<int>(sizeof(ItemUseMsg))) break;
        ItemUseMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerItemUse(m);
        break;
    }
    case MsgType::ItemRefused: {
        if (CurrentRole() != Role::Guest) break;     // only ever the host's answer
        if (payload_len < static_cast<int>(sizeof(ItemRefusedMsg))) break;
        ItemRefusedMsg m{};
        memcpy(&m, payload, sizeof(m));
        m.name[sizeof(m.name) - 1] = 0;
        OnPeerItemRefused(m);
        break;
    }
    case MsgType::SharedLog: {
        if (payload_len < 2) break;
        const char* body = static_cast<const char*>(payload);
        OnPeerSharedLog(static_cast<uint8_t>(body[0]), body + 1, static_cast<size_t>(payload_len) - 1);
        break;
    }
    case MsgType::PropAsk: {
        if (payload_len < static_cast<int>(sizeof(PropAskMsg))) break;
        PropAskMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerPropAsk(NetCurrentPlayer(), m);
        break;
    }
    case MsgType::PropAnswer: {
        if (payload_len < static_cast<int>(sizeof(PropAnswerMsg))) break;
        PropAnswerMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerPropAnswer(m);
        break;
    }
    case MsgType::PropDone: {
        if (payload_len < static_cast<int>(sizeof(PropDoneMsg))) break;
        PropDoneMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerPropDone(m);
        break;
    }
    case MsgType::CampAsk: {
        if (payload_len < static_cast<int>(sizeof(CampAskMsg))) break;
        CampAskMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerCampAsk(NetCurrentPlayer(), m);
        break;
    }
    case MsgType::CampAnswer: {
        if (payload_len < static_cast<int>(sizeof(CampAnswerMsg))) break;
        CampAnswerMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerCampAnswer(m);
        break;
    }
    case MsgType::SkillSelect: {
        if (CurrentRole() != Role::Guest) break;     // only the host changes them
        if (payload_len < static_cast<int>(sizeof(SkillSelectMsg))) break;
        SkillSelectMsg m{};
        memcpy(&m, payload, sizeof(m));
        if (m.count > sizeof(m.slots)) break;
        OnPeerSkillSelect(m);
        break;
    }
    case MsgType::Seats: {
        if (payload_len < static_cast<int>(sizeof(SeatsMsg))) break;
        SeatsMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerSeats(m);
        break;
    }
    case MsgType::RoundRng: {
        if (payload_len < static_cast<int>(sizeof(RoundRngMsg))) break;
        RoundRngMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerRoundRng(m);
        break;
    }
    case MsgType::TurnDice: {
        if (payload_len < static_cast<int>(sizeof(TurnDiceMsg))) break;
        TurnDiceMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerTurnDice(m);
        break;
    }
    case MsgType::LoadMemory: {
        if (payload_len < static_cast<int>(sizeof(LoadMemoryMsg))) break;
        LoadMemoryMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerLoadMemory(m);
        break;
    }
    case MsgType::ResolveRng: {
        if (payload_len < static_cast<int>(sizeof(ResolveRngMsg))) break;
        ResolveRngMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerResolveRng(m);
        break;
    }
    case MsgType::SeatRequest: {
        if (payload_len < static_cast<int>(sizeof(SeatRequestMsg))) break;
        SeatRequestMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerSeatRequest(m);
        break;
    }
    case MsgType::DotTick: {
        if (payload_len < static_cast<int>(sizeof(DotTickMsg))) break;
        DotTickMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerDotTick(m);
        break;
    }
    case MsgType::EffectProcess: {
        if (payload_len < static_cast<int>(sizeof(EffectProcessMsg))) break;
        EffectProcessMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerEffectProcess(m);
        break;
    }
    case MsgType::EffectApply: {
        if (payload_len < static_cast<int>(sizeof(EffectApplyMsg))) break;
        EffectApplyMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerEffectApply(m);
        break;
    }
    case MsgType::TrinketState: {
        if (payload_len < static_cast<int>(sizeof(TrinketStateMsg))) break;
        TrinketStateMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerTrinketState(m);
        break;
    }
    case MsgType::TileFight: {
        if (payload_len < static_cast<int>(sizeof(TileFightMsg))) break;
        TileFightMsg m{};
        memcpy(&m, payload, sizeof(m));
        m.area_name[sizeof(m.area_name) - 1] = 0;
        Logf("net: host stepped on fight tile %d of %s", m.tile_index, m.area_name);
        OnPeerTileFight(m);
        break;
    }
    case MsgType::PartyPos: {
        if (payload_len < static_cast<int>(sizeof(PartyPosMsg))) break;
        PartyPosMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerPartyPos(m.index, m.pos, m.torch);
        OnPeerHeroX(m.hero_x, m.hero_vx, m.hero_n > 4 ? 4 : m.hero_n);
        break;
    }
    case MsgType::BattleSurprise: {
        if (payload_len < static_cast<int>(sizeof(BattleSurpriseMsg))) break;
        BattleSurpriseMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerBattleSurprise(m.surprise);
        break;
    }
    case MsgType::CampState: {
        if (payload_len < static_cast<int>(sizeof(CampStateMsg))) break;
        CampStateMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerCampState(m);
        break;
    }
    case MsgType::HallwayMove: {
        if (payload_len < static_cast<int>(sizeof(HallwayMoveMsg))) break;
        HallwayMoveMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerHallwayMove(m);
        break;
    }
    case MsgType::AreaKnowledge: {
        if (payload_len < static_cast<int>(sizeof(AreaKnowledgeMsg))) break;
        AreaKnowledgeMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerAreaKnowledge(m);
        break;
    }
    case MsgType::PartySupplies: {
        if (payload_len < static_cast<int>(sizeof(PartySuppliesMsg))) break;
        PartySuppliesMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerPartySupplies(m);
        break;
    }
    case MsgType::PartyLayout: {
        if (payload_len < static_cast<int>(sizeof(PartyLayoutMsg))) break;
        PartyLayoutMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerPartyLayout(m);
        break;
    }
    case MsgType::CampSkill: {
        if (payload_len < static_cast<int>(sizeof(CampSkillMsg))) break;
        CampSkillMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerCampSkill(m);
        break;
    }
    case MsgType::PartyRetreat: {
        if (payload_len < static_cast<int>(sizeof(PartyRetreatMsg))) break;
        PartyRetreatMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerPartyRetreat(m.reason);
        break;
    }
    case MsgType::RetreatFailed: {
        if (payload_len < static_cast<int>(sizeof(RetreatFailedMsg))) break;
        RetreatFailedMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerRetreatFailed(m.guid, m.dice, m.fails);
        break;
    }
    case MsgType::DlcMissing: {
        if (payload_len < static_cast<int>(sizeof(DlcMissingMsg))) break;
        DlcMissingMsg m{};
        memcpy(&m, payload, sizeof(m));
        m.text[sizeof(m.text) - 1] = 0;
        for (char* c = m.text; *c; ++c) {
            if (*c < 0x20 || *c > 0x7E) *c = '?';
        }
        if (CurrentRole() != Role::Host) break;
        Logf("net: Player %u cannot load this campaign -- %s", NetCurrentPlayer() + 1u, m.text);
        char title[80] = {};
        sprintf_s(title, sizeof(title), "PLAYER %u CANNOT JOIN YET", NetCurrentPlayer() + 1u);
        SetJoinProblem(title, m.text, NetCurrentPlayer());
        break;
    }
    case MsgType::ResyncRequest: {
        // ResyncNow sends to the player whose message this is (NetCurrentPlayer).
        if (CurrentRole() != Role::Host) break;
        ResyncRequestMsg m{};
        if (payload_len >= static_cast<int>(sizeof(m))) memcpy(&m, payload, sizeof(m));
        static const char* const kWhy[] = {
            "a guest pressed FIX DESYNC",
            "a guest's Hamlet differs from the host's (found by the estate check)",
            "a guest's fight stalled and it asked for the fight again",
            "a guest's fight never started on its side",
            "a guest has the heroes in a different order",
            "a developer test on a guest asked for it",
            "a guest's Farmstead wave came out differently from the host's",
            "a guest's fight began with other monsters than the host's",
            "a hero became afflicted or virtuous outside a fight -- the guest needs the "
            "host's save for the bonuses and penalties that come with it",
            "a hero is at Death's Door on one side only (a trap or hunger outside a fight) "
            "-- the guest needs the host's save to match",
        };
        const char* why = m.reason < sizeof(kWhy) / sizeof(kWhy[0]) ? kWhy[m.reason]
                                                                    : "a guest asked for it";
        // A hero's affliction or virtue is revealed AFTER the game saved it as
        // pending; the save on disk would hand the guest the pending one again.
        if (m.reason == static_cast<uint8_t>(ResyncReason::MindState) ||
            m.reason == static_cast<uint8_t>(ResyncReason::DeathsDoor)) {
            ResyncAfterNextSave(why);
        }
        else ResyncNow(why);
        break;
    }
    case MsgType::PlayerAssign: {
        if (CurrentRole() != Role::Guest) break;
        if (payload_len < static_cast<int>(sizeof(PlayerAssignMsg))) break;
        PlayerAssignMsg m{};
        memcpy(&m, payload, sizeof(m));
        if (m.player == kNoPlace) {
            strcpy_s(g_auth_error, "Every place in this game is kept for a player who is already part of it. "
                                   "Ask the host to free one: panel (F9), Teams, \"Free this place\".");
            Logf("net: NO FREE PLACE -- %s", g_auth_error);
            g_no_place = true;
            g_manual_off = true;
            DropPeer(g_peers[0], "the host has no free place");
            break;
        }
        if (m.player >= 1 && m.player < kMaxPlayers) g_my_player = m.player;
        g_dial_backoff = 0;                    // accepted: a later drop retries promptly
        g_next_dial = 0;
        g_accepted = true;
        Logf("net: the host says this game is %s", PlayerName(g_my_player));
        NamesOnAssigned();
        break;
    }
    case MsgType::Resync: {
        if (payload_len < static_cast<int>(sizeof(ResyncMsg))) break;
        ResyncMsg r{};
        memcpy(&r, payload, sizeof(r));
        const char* why = (r.reason == 3)   ? "a desync fix was requested"
                        : (r.reason == 1)   ? "host is in the raid"
                        : (r.reason == 2)   ? "host returned to town"
                                            : "host entered a campaign";
        Logf("net: host says re-sync (%s)", why);
        if (CurrentRole() == Role::Guest && g_peers[0].have_state && g_peers[0].state.in_battle) {
            // The save carries a fight the host is part way through.
            NoteJoiningFightInProgress(r.fight_turn);
        }
        RequestRejoin(why);
        break;
    }
    case MsgType::ModList: {
        if (payload_len < static_cast<int>(sizeof(ModList))) break;
        ModList m{};
        memcpy(&m, payload, sizeof(m));
        // Clamp before trusting: count comes off the wire and indexes fixed
        // arrays on the way back out.
        if (m.count < 0) m.count = 0;
        if (m.count > kMaxMods) m.count = kMaxMods;
        // Security review 2026-12-09: the strings came unterminated off the wire and went into
        // sprintf_s (mod_check.cpp), which ends the process on overflow -- either side could crash
        // the other. Terminate them, and drop ids that are not a mod folder name.
        for (int i = 0; i < m.count; ++i) {
            m.id[i][kModIdLen - 1] = 0;
            m.name[i][kModNameLen - 1] = 0;
            for (char* q = m.id[i]; *q; ++q) {
                const char ch = *q;
                const bool ok = (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') ||
                                (ch >= 'a' && ch <= 'z') || ch == '_' || ch == '-' || ch == '.' || ch == ' ';
                if (!ok || (ch == '.' && q[1] == '.')) { m.id[i][0] = 0; break; }
            }
        }
        OnPeerModList(m);
        break;
    }
    case MsgType::GameState: {
        if (payload_len < static_cast<int>(sizeof(GameStateMsg))) break;
        GameStateMsg g{};
        memcpy(&g, payload, sizeof(g));
        if (g_cur_peer >= 0) {
            g_peers[g_cur_peer].state = g;
            g_peers[g_cur_peer].have_state = true;
            if (g.in_battle) ++g_peers[g_cur_peer].battle_reports;
        }
        LogV("net: peer is in game state %d%s", g.state,
             g.in_battle ? " (in a battle)" : "");
        break;
    }

    case MsgType::HamletInput: {
        if (payload_len < static_cast<int>(sizeof(HamletInputMsg))) break;
        HamletInputMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerHamletInput(m);
        break;
    }
    case MsgType::HamletSave: {
        if (payload_len < static_cast<int>(sizeof(HamletSaveMsg))) break;
        HamletSaveMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerHamletSave(m);
        break;
    }
    case MsgType::WaveStep: {
        if (CurrentRole() != Role::Guest) break;
        if (payload_len < static_cast<int>(sizeof(WaveStepMsg))) break;
        WaveStepMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerWaveStep(m);
        break;
    }
    case MsgType::HamletScreen: {
        if (payload_len < static_cast<int>(sizeof(HamletScreenMsg))) break;
        HamletScreenMsg m{};
        memcpy(&m, payload, sizeof(m));
        // The seat is the connection's (host side); a guest hears only the host.
        m.player = static_cast<uint8_t>(g_cur_peer >= 0 && CurrentRole() == Role::Host
                                            ? SlotPlayer(g_cur_peer) : 1);
        OnPeerHamletScreen(m);
        break;
    }
    case MsgType::PlayerName: {
        // The seat is the connection's, whatever the message claims.
        if (payload_len < static_cast<int>(sizeof(PlayerNameMsg)) || g_cur_peer < 0) break;
        PlayerNameMsg m{};
        memcpy(&m, payload, sizeof(m));
        m.name[sizeof(m.name) - 1] = 0;
        OnPeerPlayerName(SlotPlayer(g_cur_peer), m.name);
        break;
    }
    case MsgType::PlayerNames: {
        if (payload_len < static_cast<int>(sizeof(PlayerNamesMsg))) break;
        PlayerNamesMsg m{};
        memcpy(&m, payload, sizeof(m));
        for (auto& n : m.names) n[sizeof(n) - 1] = 0;
        OnPeerPlayerNames(m.names);
        break;
    }
    case MsgType::Cursor: {
        if (payload_len < static_cast<int>(sizeof(CursorMsg))) break;
        CursorMsg m{};
        memcpy(&m, payload, sizeof(m));
        OnPeerCursor(m);
        break;
    }

    case MsgType::Ping: {
        // Straight back to whoever sent it, stamp untouched.
        if (payload_len < static_cast<int>(sizeof(uint32_t)) || g_cur_peer < 0) break;
        char buf[sizeof(MsgHeader) + sizeof(uint32_t)];
        MsgHeader r{static_cast<uint8_t>(MsgType::Pong), kProtocolVersion,
                    static_cast<uint16_t>(sizeof(uint32_t))};
        memcpy(buf, &r, sizeof(r));
        memcpy(buf + sizeof(r), payload, sizeof(uint32_t));
        SendRawTo(g_peers[g_cur_peer], buf, static_cast<int>(sizeof(buf)));
        break;
    }

    case MsgType::Pong: {
        if (payload_len < static_cast<int>(sizeof(uint32_t)) || g_cur_peer < 0) break;
        uint32_t stamp = 0;
        memcpy(&stamp, payload, sizeof(stamp));
        Peer& p = g_peers[g_cur_peer];
        const int rtt = static_cast<int>(GetTickCount() - stamp);
        if (rtt < 0 || rtt > 600000) break;
        // Smoothed so one late packet does not flash the meter red.
        p.ping_ms = (p.ping_ms < 0) ? rtt : (p.ping_ms * 3 + rtt) / 4;
        break;
    }

    default:
        Logf("net: unknown message type %u", h.type);
        break;
    }
}

// Host: a decision one guest made, passed on to every other guest. Actions and
// rank moves are already in the host's (wire) numbering, so they go on as they
// came. Only what changes the fight goes on: everything else a guest sends is
// for the host alone (its position, a release, a FIX DESYNC press).
void Relay(int from, const char* msg, int len) {
    const uint8_t old = g_send_mask;
    g_send_mask = static_cast<uint8_t>(0xFF & ~(1u << from));
    SendRaw(msg, len);
    g_send_mask = old;
}

// Pulls whole messages out of one peer's reassembly buffer.
void DrainBuffer(int slot) {
    Peer& p = g_peers[slot];
    int off = 0;
    for (;;) {
        if (p.rx_used - off < static_cast<int>(sizeof(MsgHeader))) break;

        MsgHeader h{};
        memcpy(&h, p.rx + off, sizeof(h));
        const int total = static_cast<int>(sizeof(MsgHeader)) + h.length;
        if (h.length > sizeof(p.rx) - sizeof(MsgHeader)) {
            // Nonsense length: the stream is out of sync and cannot be trusted.
            Logf("net: bad framing (length %u) -- dropping the connection", h.length);
            DropPeer(p, "bad framing");
            return;
        }
        if (p.rx_used - off < total) break;      // the rest has not arrived yet

        if (CountedMsg(h.type)) ++p.rx_msgs;
        if (static_cast<MsgType>(h.type) == MsgType::Hello) {
            // Whatever version the header says: see HandleHello.
            if (!HandleHello(p, h, p.rx + off + sizeof(MsgHeader), h.length)) return;
        } else if (h.version != kProtocolVersion) {
            Logf("net: dropping message, protocol v%u (we speak v%u)",
                 h.version, kProtocolVersion);
        } else {
            ++g_received;
            const MsgType t = static_cast<MsgType>(h.type);
            constexpr size_t kHeaderBytes = sizeof(MsgHeader);   // a byte offset: rx is char
            const char* body = p.rx + off + kHeaderBytes;
            if (CurrentRole() == Role::Host && !GuestMaySend(t)) {
                static uint8_t told[256] = {};
                if (!told[h.type]) {
                    told[h.type] = 1;
                    Logf("net: REFUSED a message of type %u from %s -- only the host sends those",
                         h.type, PlayerName(SlotPlayer(slot)));
                }
                off += total;
                continue;
            }
            if (CurrentRole() == Role::Host &&
                !GuestMayMoveUnit(t, body, h.length, SlotPlayer(slot))) {
                off += total;                    // not this player's unit: not relayed, not played
                continue;
            }
            if (CurrentRole() == Role::Host && t == MsgType::Cursor && h.length >= sizeof(CursorMsg)) {
                // The cursor's owner is the connection it came on, not what the message says.
                p.rx[off + kHeaderBytes + offsetof(CursorMsg, player)] = static_cast<char>(SlotPlayer(slot));
            }
            if (CurrentRole() == Role::Host && t == MsgType::SharedLog) {
                // Whose log it is: the connection it came on, not what the message says.
                if (h.length < 2 || !SharedLogWithinLimit(SlotPlayer(slot), h.length)) {
                    off += total;
                    continue;
                }
                p.rx[off + kHeaderBytes] = static_cast<char>(SlotPlayer(slot));
                Relay(slot, p.rx + off, total);
            }
            if (CurrentRole() == Role::Host &&
                (t == MsgType::Action || t == MsgType::RankMove || t == MsgType::Cursor)) {
                Relay(slot, p.rx + off, total);
            }
            g_cur_peer = slot;
            Handle(h, body, h.length);
            g_cur_peer = -1;
            if (!p.connected) return;            // a handler may have dropped it
        }
        off += total;
    }
    if (off > 0) {
        memmove(p.rx, p.rx + off, static_cast<size_t>(p.rx_used - off));
        p.rx_used -= off;
    }
}

} // namespace

Role CurrentRole() {
    if (g_role != Role::None) return g_role;
    char role[64] = {};
    if (GetEnvironmentVariableA("DD_COOP_ROLE", role, sizeof(role))) {
        if (_stricmp(role, "host") == 0) g_role = Role::Host;
        else if (_stricmp(role, "guest") == 0) g_role = Role::Guest;
    }
    return g_role;
}

static void (*g_on_role_chosen)(Role) = nullptr;
void SetOnRoleChosen(void (*fn)(Role)) { g_on_role_chosen = fn; }

void SetRole(Role r) {
    g_role = r;
    SetEnvironmentVariableA("DD_COOP_ROLE", r == Role::Host    ? "host"
                                             : r == Role::Guest ? "guest"
                                                                : nullptr);
    Logf("net: this game is now the %s (chosen in the panel)", RoleName(r));
    // A game that joins keeps what it receives in a folder of its own.
    SaveAreaOnRole(r == Role::Guest);
    if (g_on_role_chosen) g_on_role_chosen(r);
}

const char* RoleName(Role r) {
    switch (r) {
    case Role::Host:  return "HOST";
    case Role::Guest: return "GUEST";
    default:          return "none";
    }
}

int g_mod_ready = 0;   // 0 starting up, 1 whole, -1 start-up stopped part-way

void NetSetModReady(bool ready) { g_mod_ready = ready ? 1 : -1; }
bool NetModReady() { return g_mod_ready == 1; }

bool NetStart(uint16_t port, const char* host_ip) {
    const Role role = CurrentRole();
    if (role == Role::None) {
        Logf("net: no DD_COOP_ROLE set -- transport disabled (single player)");
        return false;
    }
    if (g_mod_ready != 1) {
        const char* why = g_mod_ready == 0
            ? "DD Co-op is still loading. Try again in a moment."
            : "DD Co-op did not finish loading, so co-op is off in this game. Restart the "
              "game; if it happens again, send the log (ddcoop-*.log next to Darkest.exe).";
        Logf("net: not %s -- %s", role == Role::Host ? "hosting" : "joining", why);
        strcpy_s(role == Role::Host ? g_host_error : g_auth_error, why);
        return false;
    }
    g_target_port = port;
    strncpy_s(g_target_ip, sizeof(g_target_ip), host_ip ? host_ip : "127.0.0.1", _TRUNCATE);

    WSADATA wsa{};
    if (!g_wsa_started) {
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
            Logf("net: WSAStartup failed");
            return false;
        }
        g_wsa_started = true;
    }

    if (role == Role::Host) {
        g_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (g_listen == INVALID_SOCKET) {
            Logf("net: socket() failed (%d)", WSAGetLastError());
            return false;
        }
        // So a restart during testing does not hit a lingering TIME_WAIT.
        BOOL reuse = TRUE;
        setsockopt(g_listen, SOL_SOCKET, SO_REUSEADDR,
                   reinterpret_cast<const char*>(&reuse), sizeof(reuse));
        SetNonBlocking(g_listen);

        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(port);
        if (bind(g_listen, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR ||
            listen(g_listen, kMaxPeers) == SOCKET_ERROR) {
            const int err = WSAGetLastError();
            Logf("net: bind/listen failed (%d)", err);
            // THE PLAYER MUST SEE THIS. Windows hands out reserved port ranges
            // (Hyper-V, WSL and Docker take blocks of 100 at boot; on 2026-10-04
            // 27282-27381 held our default 27351), and a host that cannot listen
            // otherwise just looks like it is waiting for a guest forever.
            if (err == WSAEACCES || err == WSAEADDRINUSE) {
                sprintf_s(g_host_error, sizeof(g_host_error),
                          "This computer will not let the game use port %u (%s). Pick "
                          "another port below, for example %u, press Restart hosting, and "
                          "give your friends the same port.", static_cast<unsigned>(port),
                          err == WSAEACCES ? "Windows has reserved it for another program"
                                           : "another program is using it",
                          static_cast<unsigned>(port) + 250u);
            } else {
                sprintf_s(g_host_error, sizeof(g_host_error),
                          "Could not start hosting on port %u (Windows error %d).",
                          static_cast<unsigned>(port), err);
            }
            closesocket(g_listen);
            g_listen = INVALID_SOCKET;
            return false;
        }
        g_host_error[0] = 0;
        Logf("net: HOST listening on port %u", port);
        return true;
    }

    // Guest: connect, without blocking the loader thread on a peer that may not
    // be up yet. NetPoll finishes the handshake.
    g_host_addr.sin_family = AF_INET;
    g_host_addr.sin_port = htons(port);
    inet_pton(AF_INET, host_ip ? host_ip : "127.0.0.1", &g_host_addr.sin_addr);
    Logf("net: GUEST will connect to %s:%u", host_ip ? host_ip : "127.0.0.1", port);
    return true;
}

namespace {
void CloseAll() {
    for (Peer& p : g_peers) {
        if (Live(p) && CurrentRole() == Role::Host) ++g_peer_generation;
        ClosePeer(p);
        if (CurrentRole() == Role::Host) p.have_state = false;
    }
    if (g_listen != INVALID_SOCKET) { closesocket(g_listen); g_listen = INVALID_SOCKET; }
}
}  // namespace

bool NetConnect(const char* host_ip, uint16_t port) {
    if (CurrentRole() == Role::None) return false;
    CloseAll();
    g_manual_off = false;
    g_mismatch[0] = 0;
    g_auth_error[0] = 0;
    g_no_place = false;
    memset(g_reject, 0, sizeof(g_reject));
    Logf("net: %s from the panel (%s:%u)",
         CurrentRole() == Role::Host ? "hosting" : "connecting",
         host_ip ? host_ip : "-", port);
    return NetStart(port, host_ip);
}

void NetDisconnect() {
    CloseAll();
    g_manual_off = true;
    Logf("net: disconnected from the panel -- not reconnecting until Connect is pressed");
}

bool NetManuallyOff() { return g_manual_off; }
bool NetNoFreePlace() { return g_no_place; }

bool PeerVersionMismatch(char* text, size_t cap) {
    if (!g_mismatch[0]) return false;
    if (text && cap) strncpy_s(text, cap, g_mismatch, _TRUNCATE);
    return true;
}

const char* PeerModVersion() {
    for (const Peer& p : g_peers) if (p.version[0]) return p.version;
    return "";
}
bool NetListening() { return g_listen != INVALID_SOCKET; }

void NetTarget(char* ip, size_t ip_cap, int* port) {
    if (ip) strncpy_s(ip, ip_cap, g_target_ip, _TRUNCATE);
    if (port) *port = g_target_port;
}

bool NetValidIp(const char* ip) {
    in_addr a{};
    return ip && inet_pton(AF_INET, ip, &a) == 1;
}

int NetLocalAddresses(char (*out)[64], int max) {
    char name[256] = {};
    if (gethostname(name, sizeof(name)) != 0) return 0;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    addrinfo* res = nullptr;
    if (getaddrinfo(name, nullptr, &hints, &res) != 0) return 0;
    int n = 0;
    for (addrinfo* p = res; p && n < max; p = p->ai_next) {
        const sockaddr_in* sin = reinterpret_cast<const sockaddr_in*>(p->ai_addr);
        inet_ntop(AF_INET, &sin->sin_addr, out[n], 64);
        if (strncmp(out[n], "127.", 4) != 0 && strncmp(out[n], "169.254.", 8) != 0) ++n;
    }
    freeaddrinfo(res);
    return n;
}

void NetStop() {
    CloseAll();
    if (g_wsa_started) { WSACleanup(); g_wsa_started = false; }
}

namespace {
void NoDelay(SOCKET s) {
    BOOL nodelay = TRUE;                      // turn-paced, latency over throughput
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay),
               sizeof(nodelay));
}

// ---- The password handshake (net_auth.h) ----------------------------------

// A handshake record, in the clear: [u32 length][body], straight into the queue.
void SendAuthRecord(Peer& p, const void* body, uint32_t len) {
    {
        TxGuard guard;
        const char* b = static_cast<const char*>(body);
        const char* l = reinterpret_cast<const char*>(&len);
        p.tx.insert(p.tx.end(), l, l + 4);
        p.tx.insert(p.tx.end(), b, b + len);
    }
    FlushTx(p);
}

void SendAuthHello(Peer& p) {
    p.auth = 0;
    p.wire_used = 0;
    AuthCipherStop(&p.cipher);
    AuthRandom(p.my_nonce, sizeof(p.my_nonce));
    AuthHelloMsg m{};
    memcpy(m.magic, "DDA1", 4);
    m.protocol = kProtocolVersion;
    m.role = CurrentRole() == Role::Host ? 1 : 2;
    memcpy(m.nonce, p.my_nonce, sizeof(m.nonce));
    SendAuthRecord(p, &m, sizeof(m));
    p.have_salt = false;
    SecureZeroMemory(p.key, sizeof(p.key));
    if (CurrentRole() == Role::Host) {
        AuthSaltMsg sm{};
        memcpy(sm.magic, "DDS1", 4);
        memcpy(sm.salt, AuthHostSalt(), sizeof(sm.salt));
        SendAuthRecord(p, &sm, sizeof(sm));
    }
}

void SendAuthProof(Peer& p, const char* label, const uint8_t nhost[32], const uint8_t nguest[32]) {
    AuthProofMsg m{};
    memcpy(m.magic, "DDA2", 4);
    AuthProof(p.key, label, nhost, nguest, m.proof);
    SendAuthRecord(p, &m, sizeof(m));
}

// The other side does not speak this handshake: an older DD Co-op (no password
// before protocol 49), or not DD Co-op at all.
void NotOurHandshake(Peer& p) {
    const char* other = CurrentRole() == Role::Host ? "guest" : "host";
    char text[240] = {};
    sprintf_s(text, sizeof(text),
              "The %s has an older version of DD Co-op (or another program answered). You have "
              "%s. Both players need the same version of the mod.", other, DDCOOP_VERSION);
    if (strcmp(text, g_mismatch) != 0) Logf("net: VERSION MISMATCH -- %s Disconnecting.", text);
    strcpy_s(g_mismatch, text);
    DropPeer(p, "not the same version of the mod");
    if (CurrentRole() == Role::Guest) g_manual_off = true;
    else RejectIp(p.ip, 5000);
}

// The password did not match. A guest stops dialling (another try cannot fix
// it); the host turns new connections away for a few seconds -- a guesser gets
// one try per wait, not hundreds a second.
void WrongPassword(Peer& p, const char* text) {
    if (CurrentRole() == Role::Host) {
        Logf("net: a connection from %s gave the wrong password -- turned away", p.ip);
        RejectIp(p.ip, 3000);
        DropPeer(p, "wrong password");
        return;
    }
    strcpy_s(g_auth_error, text);
    Logf("net: WRONG PASSWORD -- %s", text);
    g_manual_off = true;
    DropPeer(p, "wrong password");
}

// The host first, with a number that stays the same for this host; then the guest, with a key
// made from it (player_key.h).
void SendPlayerKey(Peer& p, const uint8_t* host_number) {
    PlayerKeyMsg m{};
    if (host_number) MakePlayerKey(host_number, m.key);
    else HostNumber(m.key);
    char buf[sizeof(MsgHeader) + sizeof(PlayerKeyMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::PlayerKey), kProtocolVersion,
                static_cast<uint16_t>(sizeof(PlayerKeyMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    SendRawTo(p, buf, sizeof(buf));
}

// The link is a player's now: the game's own greeting starts.
void OnAuthed(int slot) {
    Peer& p = g_peers[slot];
    if (CurrentRole() == Role::Host) {
        ++g_connect_count;
        Logf("net: %s gave the right %s -- connected from %s, the link is encrypted",
             PlayerName(SlotPlayer(slot)),
             p.secret == kSecretInvite ? "Steam invite code" : "password", p.ip);
        SendHello(p);
        SendPlayerAssign(p, SlotPlayer(slot));
        // A guest that arrives after the host is already in a campaign passed no
        // boundary that would send it one. Only this guest gets it.
        g_cur_peer = slot;
        OnGuestConnected();
        g_cur_peer = -1;
        NamesOnPlayerConnected();
        return;
    }
    // For a guest the host IS the session: a new connection is a new one.
    ++g_peer_generation;
    ++g_connect_count;
    g_auth_error[0] = 0;
    g_no_place = false;
    Logf("net: the host accepted the password -- connected, the link is encrypted "
         "(connection #%u)", g_peer_generation);
    SendHello(p);
}

// Host: the guest on this link has said who it is. Gives it its number -- the one this player
// had before, or a new one -- and with it the slot it belongs in. Returns that slot.
int SeatGuest(int slot, const uint8_t* key) {
    uint8_t player = PlaceOf(key);
    if (player) {
        // Back before this game noticed the old link was dead (a lost Wi-Fi, a PC that was
        // switched off): the old one can never answer again.
        if (Live(g_peers[player - 1])) DropPeer(g_peers[player - 1], "the same player has connected again");
        Logf("net: a player who was here before is back -- %s again", PlayerName(player));
    } else {
        player = NewPlace(key);
        if (!player) {
            Logf("net: somebody new is at the door, but every place is kept for a player who was here "
                 "before -- free one in the panel (F9, Teams)");
            SendPlayerAssign(g_peers[slot], kNoPlace);
            g_peers[slot].refused = true;
            return slot;
        }
    }
    const int want = player - 1;
    if (want != slot) {
        // Whoever is in that slot is no player yet either (or nobody is): change places.
        TxGuard guard;
        static Peer between;           // too big for the stack
        between = std::move(g_peers[want]);
        g_peers[want] = std::move(g_peers[slot]);
        g_peers[slot] = std::move(between);
        // This one counts what the NUMBER did, across connections.
        std::swap(g_peers[want].battle_reports, g_peers[slot].battle_reports);
    }
    g_peers[want].seated = true;
    OnAuthed(want);
    return want;
}

// One handshake record. False if the connection was closed.
bool HandleAuth(int slot, const char* body, uint32_t len) {
    Peer& p = g_peers[slot];
    const bool host = CurrentRole() == Role::Host;
    if (!AuthHavePassword()) {
        Logf("net: no password is set on this game -- type one in the panel (F9, Connection)");
        if (!host) {
            strcpy_s(g_auth_error, "Type the host's password in the panel, then press Join.");
            g_manual_off = true;
        }
        DropPeer(p, "no password set here");
        return false;
    }
    if (p.auth == 0) {
        AuthHelloMsg m{};
        if (len != sizeof(m) || memcmp(body, "DDA1", 4) != 0) {
            NotOurHandshake(p);
            return false;
        }
        memcpy(&m, body, sizeof(m));
        if (m.protocol != kProtocolVersion) {
            const char* other = host ? "guest" : "host";
            char text[240] = {};
            sprintf_s(text, sizeof(text),
                      "The %s has another version of DD Co-op (protocol %u; yours is %u, %s). "
                      "Both players need the same version of the mod.", other, m.protocol,
                      kProtocolVersion, DDCOOP_VERSION);
            if (strcmp(text, g_mismatch) != 0) Logf("net: VERSION MISMATCH -- %s Disconnecting.", text);
            strcpy_s(g_mismatch, text);
            DropPeer(p, "version mismatch");
            if (!host) g_manual_off = true;
            else RejectIp(p.ip, 5000);
            return false;
        }
        if (m.role == (host ? 1 : 2)) {
            Logf("net: the other game is also a %s -- one must host and the others join",
                 host ? "host" : "guest");
            DropPeer(p, "both the same role");
            return false;
        }
        memcpy(p.their_nonce, m.nonce, sizeof(p.their_nonce));
        // The guest proves itself first, once the host's salt has come; the host answers only
        // once it has.
        p.auth = 1;
        return p.connected;
    }
    if (!host && !p.have_salt) {
        AuthSaltMsg sm{};
        if (len != sizeof(sm) || memcmp(body, "DDS1", 4) != 0) {
            NotOurHandshake(p);
            return false;
        }
        memcpy(&sm, body, sizeof(sm));
        if (!AuthKey(kSecretPassword, sm.salt, p.key)) {
            DropPeer(p, "could not derive the key");
            return false;
        }
        p.have_salt = true;
        SendAuthProof(p, "proof|2|", p.their_nonce, p.my_nonce);
        return p.connected;
    }
    AuthProofMsg m{};
    if (len != sizeof(m) || memcmp(body, "DDA2", 4) != 0) {
        NotOurHandshake(p);
        return false;
    }
    memcpy(&m, body, sizeof(m));
    const uint8_t* nhost = host ? p.my_nonce : p.their_nonce;
    const uint8_t* nguest = host ? p.their_nonce : p.my_nonce;
    uint8_t expected[32];
    bool proved = false;
    if (host) {
        // The password; or, on a connection that came through this host's own Steam link, the
        // invite code Steam shows to friends (it is useless for a direct-IP join).
        const bool via_steam = !strcmp(p.ip, "127.0.0.1") && SteamLinkOwnsLocalPort(p.src_port);
        for (int which = kSecretPassword; which <= kSecretInvite && !proved; ++which) {
            if (which == kSecretInvite && !via_steam) break;
            if (!AuthKey(which, AuthHostSalt(), p.key)) continue;
            AuthProof(p.key, "proof|2|", nhost, nguest, expected);
            proved = AuthSame(expected, m.proof, sizeof(expected));
            if (proved) p.secret = which;
        }
    } else {
        AuthProof(p.key, "proof|1|", nhost, nguest, expected);
        proved = AuthSame(expected, m.proof, sizeof(expected));
    }
    if (!proved) {
        WrongPassword(p, "The host's password is not the one you typed. Check it with the host, "
                         "then press Join again.");
        return false;
    }
    if (host) SendAuthProof(p, "proof|1|", nhost, nguest);
    if (!AuthCipherStart(&p.cipher, p.key, host, nhost, nguest)) {
        DropPeer(p, "could not start the encryption");
        return false;
    }
    p.auth = 2;
    if (host) SendPlayerKey(p, nullptr);     // a player once the guest has answered it (SeatGuest)
    return p.connected;
}

// Everything whole in the peer's wire buffer: handshake records, then sealed
// game messages opened into rx and handled.
void ReadWire(int slot) {
    Peer& p = g_peers[slot];
    int off = 0;
    while (p.connected) {
        if (p.wire_used - off < 4) break;
        uint32_t len = 0;
        memcpy(&len, p.wire + off, 4);
        if (p.auth < 2) {
            // Nothing large is read from a stranger.
            if (len < sizeof(AuthProofMsg) || len > sizeof(AuthHelloMsg)) {
                NotOurHandshake(p);
                return;
            }
        } else if (len < 24 || len > sizeof(p.wire) - 4) {
            Logf("net: bad framing (length %u) -- dropping the connection", len);
            DropPeer(p, "bad framing");
            return;
        }
        if (p.wire_used - off - 4 < static_cast<int>(len)) break;   // not all here yet
        const char* body = p.wire + off + 4;
        off += 4 + static_cast<int>(len);
        if (p.auth < 2) {
            if (!HandleAuth(slot, body, len)) return;
            continue;
        }
        const int n = static_cast<int>(len) - 24;
        if (p.rx_used + n > static_cast<int>(sizeof(p.rx))) {
            DropPeer(p, "receive buffer full");
            return;
        }
        if (!AuthOpen(&p.cipher, body, static_cast<int>(len), p.rx + p.rx_used)) {
            Logf("net: a message from %s failed its check (changed, repeated or out of order on "
                 "the way) -- closing the connection",
                 CurrentRole() == Role::Host ? PlayerName(SlotPlayer(slot)) : "the host");
            DropPeer(p, "a message failed its check");
            return;
        }
        p.rx_used += n;
        if (p.refused) {               // it was told; what it still says is not read
            p.rx_used = 0;
            continue;
        }
        if (!p.seated) {
            // The first message of a new link, either way, alone in its record.
            MsgHeader h{};
            PlayerKeyMsg m{};
            if (n == static_cast<int>(sizeof(h) + sizeof(m))) {
                memcpy(&h, p.rx, sizeof(h));
                memcpy(&m, p.rx + sizeof(h), sizeof(m));
            }
            if (static_cast<MsgType>(h.type) != MsgType::PlayerKey || h.length != sizeof(m)) {
                DropPeer(p, "it did not say who it is");
                return;
            }
            p.rx_used = 0;
            if (CurrentRole() == Role::Guest) {
                p.seated = true;
                SendPlayerKey(p, m.key);
                OnAuthed(slot);
                continue;
            }
            memmove(p.wire, p.wire + off, static_cast<size_t>(p.wire_used - off));
            p.wire_used -= off;
            // It may be in another slot from here on: what else has arrived is read there.
            ReadWire(SeatGuest(slot, m.key));
            return;
        }
        DrainBuffer(slot);
    }
    if (!p.connected) return;
    if (off > 0) {
        memmove(p.wire, p.wire + off, static_cast<size_t>(p.wire_used - off));
        p.wire_used -= off;
    }
}

// Host: take every guest waiting at the door, at any time -- a third player can
// join a game already under way.
void AcceptGuests() {
    if (g_listen == INVALID_SOCKET) return;
    for (int guard = 0; guard < 4; ++guard) {
        sockaddr_in from{};
        int flen = sizeof(from);
        const SOCKET s = accept(g_listen, reinterpret_cast<sockaddr*>(&from), &flen);
        if (s == INVALID_SOCKET) return;          // WSAEWOULDBLOCK: nobody yet
        char ip[64] = {};
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
        if (IpRejected(ip)) {                     // before a seat is freed for it below
            closesocket(s);                       // a guest we just turned away
            continue;
        }
        int slot = -1;
        for (int i = 0; i < kMaxPeers; ++i) {
            if (!g_peers[i].connected) { slot = i; break; }
        }
        // A seat held by a connection that never became a player goes to the new
        // one: dialling in and staying silent must not fill the game.
        for (int i = 0; slot < 0 && i < kMaxPeers; ++i) {
            if (g_peers[i].connected && !g_peers[i].seated) {
                DropPeer(g_peers[i], "a newer connection needed the seat");
                slot = i;
            }
        }
        if (slot < 0) {
            Logf("net: a ninth player tried to join from %s -- the game is full (8 players)", ip);
            closesocket(s);
            continue;
        }
        Peer& p = g_peers[slot];
        ClosePeer(p);
        p.s = s;
        SetNonBlocking(s);
        NoDelay(s);
        p.connected = true;
        p.have_state = false;
        p.version[0] = 0;
        strcpy_s(p.ip, ip);
        p.src_port = ntohs(from.sin_port);
        Logf("net: a connection from %s:%u -- checking the password", ip, ntohs(from.sin_port));
        SendAuthHello(p);
    }
}

// Guest: dial the host, without blocking the frame on a host that may not be up.
void DialHost() {
    Peer& p = g_peers[0];
    if (p.s == INVALID_SOCKET) {
        if (g_next_dial && static_cast<int>(GetTickCount() - g_next_dial) < 0) return;
        p.s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (p.s == INVALID_SOCKET) return;
        SetNonBlocking(p.s);
        connect(p.s, reinterpret_cast<sockaddr*>(&g_host_addr), sizeof(g_host_addr));
        p.connect_pending = true;
        return;                                // give it a frame
    }
    if (!p.connect_pending) return;
    fd_set wr, ex;
    FD_ZERO(&wr); FD_SET(p.s, &wr);
    FD_ZERO(&ex); FD_SET(p.s, &ex);
    timeval tv{0, 0};
    if (select(0, nullptr, &wr, &ex, &tv) <= 0) return;
    if (FD_ISSET(p.s, &ex)) {
        ClosePeer(p);
        DialFailed("the host did not answer");
        return;
    }
    if (FD_ISSET(p.s, &wr)) {
        NoDelay(p.s);
        p.connect_pending = false;
        p.connected = true;
        p.rx_used = 0;
        p.tx_msgs = 0;
        p.rx_msgs = 0;
        Logf("net: reached the host -- checking the password");
        SendAuthHello(p);
    }
}

// Guest: the host closed the link in the middle of the handshake -- after this
// game's proof, that is the host saying no to the password.
bool RefusedByHost(Peer& p) {
    if (CurrentRole() != Role::Guest || p.auth != 1) return false;
    WrongPassword(p, "The host turned this game away: its password is not the one you typed. "
                     "Check the password with the host, then press Join again.");
    return true;
}

void ReadPeer(int slot) {
    Peer& p = g_peers[slot];
    for (int guard = 0; guard < 32 && p.connected; ++guard) {
        const int room = static_cast<int>(sizeof(p.wire)) - p.wire_used;
        if (room <= 0) { DropPeer(p, "receive buffer full"); return; }

        const int n = recv(p.s, p.wire + p.wire_used, room, 0);
        if (n == 0) {
            if (!RefusedByHost(p)) DropPeer(p, "closed by peer");
            return;
        }
        if (n == SOCKET_ERROR) {
            const int err = WSAGetLastError();
            if (err == WSAEWOULDBLOCK) break;          // nothing more waiting
            if (!RefusedByHost(p)) DropPeer(p, "recv failed");
            return;
        }
        p.wire_used += n;
        ReadWire(slot);
    }
}
}  // namespace

void NetSetTestLag(int lag_ms, int jitter_ms) {
    g_test_lag_ms = lag_ms > 0 ? lag_ms : 0;
    g_test_jitter_ms = jitter_ms > 0 ? jitter_ms : 0;
    if (g_test_lag_ms) {
        Logf("net: DEVELOPER TEST -- every message leaves %d ms late (+ up to %d ms)",
             g_test_lag_ms, g_test_jitter_ms);
    }
}

void NetPoll() {
    PumpSteamLink();   // the Steam relay, when a game is joined or hosted through Steam
    for (Peer& p : g_peers) {
        if (p.connected && (!p.tx.empty() || !p.lag_due.empty())) FlushTx(p);
    }
    const Role role = CurrentRole();
    if (role == Role::None) return;
    if (g_manual_off) return;          // Disconnect was pressed

    if (role == Role::Host) AcceptGuests();
    else if (!g_peers[0].connected) DialHost();

    {
        static DWORD since = GetTickCount();
        const DWORD now = GetTickCount();
        if (now - since >= 60000) {
            since = now;
            uint32_t msgs = 0, bytes = 0;
            int top[4] = {-1, -1, -1, -1};
            for (int t = 0; t < 256; ++t) {
                msgs += g_tx_count[t];
                bytes += g_tx_bytes[t];
                for (int k = 0; k < 4; ++k) {
                    if (top[k] < 0 || g_tx_count[t] > g_tx_count[top[k]]) {
                        for (int j = 3; j > k; --j) top[j] = top[j - 1];
                        top[k] = t;
                        break;
                    }
                }
            }
            if (msgs) {
                char most[160] = {};
                for (int k = 0; k < 4; ++k) {
                    if (top[k] < 0 || !g_tx_count[top[k]]) break;
                    char one[40];
                    sprintf_s(one, "%stype %d x%u", k ? ", " : "", top[k], g_tx_count[top[k]]);
                    strcat_s(most, one);
                }
                Logf("net: sent %u messages (%u KB) in the last minute, to all players -- most: %s",
                     msgs, bytes / 1024, most);
            }
            memset(g_tx_count, 0, sizeof(g_tx_count));
            memset(g_tx_bytes, 0, sizeof(g_tx_bytes));
        }
    }

    // PING METER: one Ping a second to each machine this one talks to. It only
    // measures, for the panel; nothing waits on it or decides by it.
    {
        const DWORD now = GetTickCount();
        for (Peer& p : g_peers) {
            if (!Live(p) || (p.ping_sent_at && now - p.ping_sent_at < 1000)) continue;
            p.ping_sent_at = now;
            const uint32_t stamp = now;
            char buf[sizeof(MsgHeader) + sizeof(uint32_t)];
            MsgHeader h{static_cast<uint8_t>(MsgType::Ping), kProtocolVersion,
                        static_cast<uint16_t>(sizeof(uint32_t))};
            memcpy(buf, &h, sizeof(h));
            memcpy(buf + sizeof(h), &stamp, sizeof(stamp));
            SendRawTo(p, buf, static_cast<int>(sizeof(buf)));
        }
    }

    for (int i = 0; i < kMaxPeers; ++i) {
        if (g_peers[i].connected) ReadPeer(i);
    }
}

void SendBattleSeed(uint32_t seed) {
    if (CurrentRole() != Role::Host) return;
    struct { uint32_t seed; } p{seed};
    if (SendMsg(MsgType::BattleSeed, p)) {
        Logf("net: sent BATTLE SEED %u to the guest", seed);
    }
}

void SendAction(const ActionMsg& in) {
    // Out in the HOST's numbering, always. On the host this is the identity; on
    // the guest it turns local monster ids into the ones the host will recognise.
    ActionMsg a = in;
    a.actor_guid = ToWireGuid(a.actor_guid);
    for (int k = 0; k < a.target_count && k < kMaxTargets; ++k) {
        a.targets[k] = ToWireGuid(a.targets[k]);
    }

    const int count = (a.target_count > kMaxTargets) ? kMaxTargets : a.target_count;
    const uint16_t bytes = ActionMsgBytes(count);

    char buf[sizeof(MsgHeader) + sizeof(ActionMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::Action), kProtocolVersion, bytes};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &a, bytes);
    if (SendRaw(buf, static_cast<int>(sizeof(h) + bytes))) {
        Logf("net: sent ACTION seq=%u kind=%u guid=%u skillId=%d move=%d targets=%d rank=%u",
             a.seq, a.kind, a.actor_guid, a.skill_id, static_cast<int>(a.move_ranks),
             count, a.target_rank);
    }
    // DEVELOPER TEST ([diag] test_foreign_move=1, a guest): once per run, the same move again for a
    // unit nobody owns. The host must refuse it -- "net: REFUSED a move" in its log (qt.py
    // foreign_move) -- proving the ownership check fires (security review 2026-12-09).
    static int foreign = -1;
    if (foreign < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        if (char* slash = strrchr(ini, '\\')) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        foreign = DdcIniInt("diag", "test_foreign_move", 0, ini) > 0 ? 1 : 0;
    }
    if (foreign == 1 && CurrentRole() == Role::Guest) {
        foreign = 2;
        ActionMsg f = a;
        f.actor_guid = 0x7FFFFFF0u;
        char* body = &buf[sizeof(h)];
        memcpy(body, &f, bytes);
        SendRaw(buf, static_cast<int>(sizeof(h) + bytes));
        Logf("net: DEVELOPER TEST -- sent a move for unit %u, which nobody owns (the host must refuse it)",
             f.actor_guid);
    }
}

void SendBattleStart(const BattleStartMsg& m) {
    char buf[sizeof(MsgHeader) + sizeof(BattleStartMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::BattleStart), kProtocolVersion,
                static_cast<uint16_t>(sizeof(BattleStartMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    SendRaw(buf, static_cast<int>(sizeof(buf)));
}

void SendGuidMap(const GuidMapMsg& m) {
    char buf[sizeof(MsgHeader) + sizeof(GuidMapMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::GuidMap), kProtocolVersion,
                static_cast<uint16_t>(sizeof(GuidMapMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    SendRaw(buf, static_cast<int>(sizeof(buf)));
}

void SendRankMove(uint32_t guid, int amount) {
    RankMoveMsg m{};
    m.guid = ToWireGuid(guid);
    m.amount = amount;
    char buf[sizeof(MsgHeader) + sizeof(RankMoveMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::RankMove), kProtocolVersion,
                static_cast<uint16_t>(sizeof(RankMoveMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    SendRaw(buf, static_cast<int>(sizeof(buf)));
}

bool TakeRemoteRankMove(uint32_t guid, int* amount) {
    for (auto& p : g_moves) {
        if (p.used || FromWireGuid(p.guid) != guid) continue;
        if (amount) *amount = p.amount;
        p.used = true;
        return true;
    }
    return false;
}

void SendSaveBegin(const SaveBeginMsg& m) {
    char buf[sizeof(MsgHeader) + sizeof(SaveBeginMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::SaveBegin), kProtocolVersion,
                static_cast<uint16_t>(sizeof(SaveBeginMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    SendRaw(buf, static_cast<int>(sizeof(buf)));
}

void SendSaveChunk(const SaveChunkHeader& c, const char* data) {
    const size_t payload = sizeof(SaveChunkHeader) + c.len;
    std::vector<char> buf(sizeof(MsgHeader) + payload);
    MsgHeader h{static_cast<uint8_t>(MsgType::SaveChunk), kProtocolVersion,
                static_cast<uint16_t>(payload)};
    memcpy(buf.data(), &h, sizeof(h));
    memcpy(buf.data() + sizeof(h), &c, sizeof(c));
    if (c.len && data) memcpy(buf.data() + sizeof(h) + sizeof(c), data, c.len);
    SendRaw(buf.data(), static_cast<int>(buf.size()));
}

void SendSaveEnd(const SaveEndMsg& m) {
    char buf[sizeof(MsgHeader) + sizeof(SaveEndMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::SaveEnd), kProtocolVersion,
                static_cast<uint16_t>(sizeof(SaveEndMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    SendRaw(buf, static_cast<int>(sizeof(buf)));
}

void SendPartyState(const PartyStateMsg& m) {
    char buf[sizeof(MsgHeader) + sizeof(PartyStateMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::PartyState), kProtocolVersion,
                static_cast<uint16_t>(sizeof(PartyStateMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    SendRaw(buf, static_cast<int>(sizeof(buf)));
}

void SendResolveRng(const ResolveRngMsg& m) {
    char buf[sizeof(MsgHeader) + sizeof(ResolveRngMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::ResolveRng), kProtocolVersion,
                static_cast<uint16_t>(sizeof(ResolveRngMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    SendRaw(buf, static_cast<int>(sizeof(buf)));
}

void SendRoundRng(const RoundRngMsg& m) {
    char buf[sizeof(MsgHeader) + sizeof(RoundRngMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::RoundRng), kProtocolVersion,
                static_cast<uint16_t>(sizeof(RoundRngMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    SendRaw(buf, static_cast<int>(sizeof(buf)));
}

void SendTurnDice(const TurnDiceMsg& m) {
    SendMsg(MsgType::TurnDice, m);
}

void SendLoadMemory(const LoadMemoryMsg& m) {
    SendMsg(MsgType::LoadMemory, m);
}

void SendSeats(const SeatsMsg& m) {
    char buf[sizeof(MsgHeader) + sizeof(SeatsMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::Seats), kProtocolVersion,
                static_cast<uint16_t>(sizeof(SeatsMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    SendRaw(buf, static_cast<int>(sizeof(buf)));
}

void SendSeatRequest(const SeatRequestMsg& m, uint8_t to_player) {
    char buf[sizeof(MsgHeader) + sizeof(SeatRequestMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::SeatRequest), kProtocolVersion,
                static_cast<uint16_t>(sizeof(SeatRequestMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    // A release request is for the unit's owner: another guest would release a
    // unit it does not have.
    const uint8_t old = NetSetSendMask(to_player == kNetAllPlayers
                                           ? kNetAllPlayers
                                           : static_cast<uint8_t>(1u << to_player));
    SendRaw(buf, static_cast<int>(sizeof(buf)));
    NetSetSendMask(old);
}

void SendDotTick(const DotTickMsg& m) {
    char buf[sizeof(MsgHeader) + sizeof(DotTickMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::DotTick), kProtocolVersion,
                static_cast<uint16_t>(sizeof(DotTickMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    SendRaw(buf, static_cast<int>(sizeof(buf)));
}

void SendEffectProcess(const EffectProcessMsg& m) {
    char buf[sizeof(MsgHeader) + sizeof(EffectProcessMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::EffectProcess), kProtocolVersion,
                static_cast<uint16_t>(sizeof(EffectProcessMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    SendRaw(buf, static_cast<int>(sizeof(buf)));
}

void SendEffectApply(const EffectApplyMsg& m) {
    char buf[sizeof(MsgHeader) + sizeof(EffectApplyMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::EffectApply), kProtocolVersion,
                static_cast<uint16_t>(sizeof(EffectApplyMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    SendRaw(buf, static_cast<int>(sizeof(buf)));
}

void SendItemUse(const ItemUseMsg& m) {
    char buf[sizeof(MsgHeader) + sizeof(ItemUseMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::ItemUse), kProtocolVersion,
                static_cast<uint16_t>(sizeof(ItemUseMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    SendRaw(buf, static_cast<int>(sizeof(buf)));
}

void SendPropAsk(const PropAskMsg& m) { SendMsg(MsgType::PropAsk, m); }
void SendPropDone(const PropDoneMsg& m) { SendMsg(MsgType::PropDone, m); }
void SendPropAnswer(uint8_t player, const PropAnswerMsg& m) {
    const uint8_t old = NetSetSendMask(static_cast<uint8_t>(1u << player));
    SendMsg(MsgType::PropAnswer, m);
    NetSetSendMask(old);
}

void SendCampAsk(const CampAskMsg& m) { SendMsg(MsgType::CampAsk, m); }

void SendCampAnswer(uint8_t player, const CampAnswerMsg& m) {
    const uint8_t old = NetSetSendMask(static_cast<uint8_t>(1u << player));
    SendMsg(MsgType::CampAnswer, m);
    NetSetSendMask(old);
}

void SendSharedLog(uint8_t player, const char* text, size_t len) {
    if (!len || len > kSharedLogMax) return;
    MsgHeader h{static_cast<uint8_t>(MsgType::SharedLog), kProtocolVersion, static_cast<uint16_t>(len + 1)};
    std::vector<char> buf(sizeof(h) + 1 + len);
    memcpy(buf.data(), &h, sizeof(h));
    buf[sizeof(h)] = static_cast<char>(player);
    memcpy(buf.data() + sizeof(h) + 1, text, len);
    SendRaw(buf.data(), static_cast<int>(buf.size()));
}

void SendSkillSelect(const SkillSelectMsg& m) {
    SendMsg(MsgType::SkillSelect, m);
}

void SendItemRefused(uint8_t player, const ItemRefusedMsg& m) {
    const uint8_t old = NetSetSendMask(static_cast<uint8_t>(1u << player));
    SendMsg(MsgType::ItemRefused, m);
    NetSetSendMask(old);
}

void SendTrinketState(const TrinketStateMsg& m) {
    char buf[sizeof(MsgHeader) + sizeof(TrinketStateMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::TrinketState), kProtocolVersion,
                static_cast<uint16_t>(sizeof(TrinketStateMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    SendRaw(buf, static_cast<int>(sizeof(buf)));
}

void SendTileFight(const TileFightMsg& m) {
    char buf[sizeof(MsgHeader) + sizeof(TileFightMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::TileFight), kProtocolVersion,
                static_cast<uint16_t>(sizeof(TileFightMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    SendRaw(buf, static_cast<int>(sizeof(buf)));
}

void SendPartyPos(int index, float pos, float torch, const float* hero_x,
                  const float* hero_vx, int hero_n) {
    PartyPosMsg m{};
    m.index = index;
    m.pos = pos;
    m.torch = torch;
    m.hero_n = static_cast<uint8_t>(hero_n > 4 ? 4 : (hero_n < 0 ? 0 : hero_n));
    for (int i = 0; i < m.hero_n; ++i) {
        m.hero_x[i] = hero_x[i];
        m.hero_vx[i] = hero_vx[i];
    }
    char buf[sizeof(MsgHeader) + sizeof(PartyPosMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::PartyPos), kProtocolVersion,
                static_cast<uint16_t>(sizeof(PartyPosMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    SendRaw(buf, static_cast<int>(sizeof(buf)));
}

void SendAreaTiles(const AreaTilesMsg& m) { SendMsg(MsgType::AreaTiles, m); }

void SendAreaMove(const char* name, int index) {
    AreaMoveMsg m{};
    strncpy_s(m.name, sizeof(m.name), name ? name : "", _TRUNCATE);
    m.index = index;
    char buf[sizeof(MsgHeader) + sizeof(AreaMoveMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::AreaMove), kProtocolVersion,
                static_cast<uint16_t>(sizeof(AreaMoveMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    SendRaw(buf, static_cast<int>(sizeof(buf)));
}

void SendResyncRequest(ResyncReason why) {
    ResyncRequestMsg m{};
    m.reason = static_cast<uint8_t>(why);
    SendMsg(MsgType::ResyncRequest, m);
    Logf("net: asked the host to send its campaign again (%s)",
         why == ResyncReason::Button ? "FIX DESYNC was pressed" : "found automatically");
}

void SendHamletInput(const HamletInputMsg& m) {
    SendMsg(MsgType::HamletInput, m);
}

void SendHamletScreen(const HamletScreenMsg& m) {
    SendMsg(MsgType::HamletScreen, m);
}

void SendWaveStep(const WaveStepMsg& m) {
    SendMsg(MsgType::WaveStep, m);
}

void SendHamletSave(const HamletSaveMsg& m) {
    SendMsg(MsgType::HamletSave, m);
}

void SendPlayerName(const PlayerNameMsg& m) {
    SendMsg(MsgType::PlayerName, m);
}

void SendPlayerNames(const PlayerNamesMsg& m) {
    SendMsg(MsgType::PlayerNames, m);
}

void SendCursor(const CursorMsg& m) {
    SendMsg(MsgType::Cursor, m);
}

void SendCampState(const CampStateMsg& m) {
    SendMsg(MsgType::CampState, m);
}

void SendCampSkill(const CampSkillMsg& m) {
    SendMsg(MsgType::CampSkill, m);
}

void SendHallwayMove(const HallwayMoveMsg& m) {
    SendMsg(MsgType::HallwayMove, m);
}

void SendAreaKnowledge(const AreaKnowledgeMsg& m) {
    SendMsg(MsgType::AreaKnowledge, m);
}

void SendPartySupplies(const PartySuppliesMsg& m) {
    SendMsg(MsgType::PartySupplies, m);
}

void SendPartyLayout(const PartyLayoutMsg& m) {
    SendMsg(MsgType::PartyLayout, m);
}

void SendPartyRetreat(const PartyRetreatMsg& m) {
    SendMsg(MsgType::PartyRetreat, m);
}

void SendRetreatFailed(const RetreatFailedMsg& m) {
    SendMsg(MsgType::RetreatFailed, m);
}

void SendBattleSurprise(const BattleSurpriseMsg& m) {
    SendMsg(MsgType::BattleSurprise, m);
}

void SendDlcMissing(const DlcMissingMsg& m) {
    SendMsg(MsgType::DlcMissing, m);
}

void SendResync(const ResyncMsg& m) {
    char buf[sizeof(MsgHeader) + sizeof(ResyncMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::Resync), kProtocolVersion,
                static_cast<uint16_t>(sizeof(ResyncMsg))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    SendRaw(buf, static_cast<int>(sizeof(buf)));
}

void SendModList(const ModList& m) {
    char buf[sizeof(MsgHeader) + sizeof(ModList)];
    MsgHeader h{static_cast<uint8_t>(MsgType::ModList), kProtocolVersion,
                static_cast<uint16_t>(sizeof(ModList))};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, sizeof(m));
    SendRaw(buf, static_cast<int>(sizeof(buf)));
}

void SendGameState(const GameStateMsg& m) {
    // One per peer: each carries the counts for its own connection.
    for (int i = 0; i < kMaxPeers; ++i) {
        Peer& p = g_peers[i];
        if (!(g_send_mask & (1u << i)) || !Live(p)) continue;
        GameStateMsg mine = m;
        mine.sent = p.tx_msgs;
        mine.received = p.rx_msgs;
        char buf[sizeof(MsgHeader) + sizeof(GameStateMsg)];
        MsgHeader h{static_cast<uint8_t>(MsgType::GameState), kProtocolVersion,
                    static_cast<uint16_t>(sizeof(GameStateMsg))};
        memcpy(buf, &h, sizeof(h));
        memcpy(buf + sizeof(h), &mine, sizeof(mine));
        SendRawTo(p, buf, static_cast<int>(sizeof(buf)));
    }
}

uint32_t NetBattleReports(uint8_t player) {
    if (CurrentRole() != Role::Host || player < 1 || player > kMaxPeers) return 0;
    return g_peers[player - 1].battle_reports;
}

int NetPingMs(uint8_t player) {
    int slot = -1;
    if (CurrentRole() == Role::Host) {
        if (player >= 1 && player <= kMaxPeers) slot = player - 1;
    } else if (player == 0) {
        slot = 0;
    }
    if (slot < 0 || !Live(g_peers[slot])) return -1;
    return g_peers[slot].ping_ms;
}

bool NetLinkQuiet(uint8_t player) {
    int slot = -1;
    if (CurrentRole() == Role::Host) {
        if (player < 1 || player > kMaxPeers) return false;
        slot = player - 1;
    } else if (player == 0) {
        slot = 0;
    }
    if (slot < 0) return false;
    const Peer& p = g_peers[slot];
    return Live(p) && p.have_state && p.state.sent == p.rx_msgs &&
           p.state.received == p.tx_msgs;
}

uint32_t NetTrafficStamp() {
    uint32_t n = 0;
    for (const Peer& p : g_peers) n += p.tx_msgs + p.rx_msgs;
    return n;
}

bool PeerGameState(GameStateMsg* out) {
    for (const Peer& p : g_peers) {
        if (!p.have_state) continue;
        if (out) *out = p.state;
        return true;
    }
    return false;
}

bool PlayerGameState(uint8_t player, GameStateMsg* out) {
    if (CurrentRole() == Role::Host) {
        if (player < 1 || player > kMaxPeers) return false;
        const Peer& p = g_peers[player - 1];
        if (!Live(p) || !p.have_state) return false;
        if (out) *out = p.state;
        return true;
    }
    // A guest hears only the host.
    if (player != 0 || !g_peers[0].have_state) return false;
    if (out) *out = g_peers[0].state;
    return true;
}

bool PeerInBattle() {
    for (const Peer& p : g_peers) if (p.have_state && p.state.in_battle) return true;
    return false;
}

bool NetPlayerInBattle(uint8_t player) {
    GameStateMsg g{};
    return PlayerGameState(player, &g) && g.in_battle != 0;
}

bool NetPlayerConnected(uint8_t player) {
    if (CurrentRole() == Role::Host) {
        if (player == 0) return true;
        return player <= kMaxPeers && Live(g_peers[player - 1]);
    }
    if (player == g_my_player) return true;
    return player == 0 && Live(g_peers[0]);   // others: seats.cpp knows from the host
}

uint8_t NetMyPlayer() {
    return CurrentRole() == Role::Guest ? g_my_player : 0;
}

uint8_t NetCurrentPlayer() {
    return g_cur_peer < 0 ? kNetAllPlayers : SlotPlayer(g_cur_peer);
}

uint8_t NetSetSendMask(uint8_t players) {
    // Players to slots: on the host, player p is slot p-1; a guest only has the host.
    uint8_t slots = 0;
    if (players == kNetAllPlayers) slots = 0xFF;
    else if (CurrentRole() == Role::Host) slots = static_cast<uint8_t>(players >> 1);
    else slots = (players & 1) ? 1 : 0;
    const uint8_t old = g_send_mask;
    g_send_mask = slots;
    // Returned in the same currency as it was given, so it can be put back.
    if (old == 0xFF) return kNetAllPlayers;
    return CurrentRole() == Role::Host ? static_cast<uint8_t>(old << 1) : (old & 1);
}

void NetAddCampaignTarget(uint8_t player) {
    if (player == kNetAllPlayers) g_campaign_mask = kNetAllPlayers;
    else if (player < kMaxPlayers && g_campaign_mask != kNetAllPlayers) {
        g_campaign_mask |= static_cast<uint8_t>(1u << player);
    }
}

uint8_t NetTakeCampaignTargets() {
    const uint8_t m = g_campaign_mask;
    g_campaign_mask = 0;
    return m ? m : kNetAllPlayers;
}

unsigned NetConnectCount() { return g_connect_count; }
unsigned NetDropCount() { return g_drop_count; }

void SendStateSnapshot(const SnapshotMsg& m) {
    // Only the actors actually present go on the wire.
    const int count = (m.count > kMaxSnapshotActors) ? kMaxSnapshotActors : m.count;
    const uint16_t bytes = static_cast<uint16_t>(
        sizeof(SnapshotMsg) - sizeof(SnapshotActor) * (kMaxSnapshotActors - count));

    char buf[sizeof(MsgHeader) + sizeof(SnapshotMsg)];
    MsgHeader h{static_cast<uint8_t>(MsgType::StateSnapshot), kProtocolVersion, bytes};
    memcpy(buf, &h, sizeof(h));
    memcpy(buf + sizeof(h), &m, bytes);
    SendRaw(buf, static_cast<int>(sizeof(h) + bytes));
}

uint32_t ReceivedBattleSeed() { return g_received_seed; }

bool NetIsUp() { return AnyConnected(); }

// Whether a peer is actually on the other end right now. The gate uses this to
// tell "the other player is thinking" from "the other player is gone" -- the
// distinction UDP could not make, and the reason the gate needed a timeout at
// all rather than simply waiting.
unsigned NetPeerGeneration() { return g_peer_generation; }

bool NetPeerConnected() { return AnyConnected(); }

const char* NetHostError() { return g_host_error; }

const char* NetAuthError() { return g_auth_error; }

} // namespace ddc
