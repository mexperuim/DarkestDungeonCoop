// steam_link.cpp -- see steam_link.h.
//
// THE STEAM SIDE IS ISteamNetworking (SendP2PPacket).
// Measured 2026-12-06 on the dev rig, two processes on ONE Steam account:
// ISteamNetworking carried packets both ways (118 / 109 in 22 s), while
// ISteamNetworkingSockets refuses to connect an identity to itself (ConnectP2P
// returns 0) and ISteamNetworkingMessages answers 35. Only the old interface
// can therefore be tested on one machine with the SAME calls players make --
// [diag] steam_self_test addresses our own SteamID and keeps the games apart by
// channel (scratchpad steam_self.py was the measurement).
//
// THE STREAM OVER PACKETS. Steam P2P is connectionless, so each relayed TCP
// stream is framed in reliable, ordered packets:
//   [u8 type][u32 key][u32 gen] (+ payload)
//   type 1 OPEN  guest -> host, payload u16 = the channel the guest reads
//        2 DATA  either way, payload = stream bytes
//        3 CLOSE either way: that stream is over
//        4 ACK   host -> guest: OPEN taken, the game side is being dialled
// key = random per guest process (tells guests apart, also on one account);
// gen = per local dial (a stale stream's packets are recognised and refused).
//
// Struct layouts read here (Windows packs callbacks to 8):
//   P2PSessionRequest_t        (1202)  CSteamID at +0
//   P2PSessionConnectFail_t    (1203)  CSteamID at +0, u8 error at +8
//   GameRichPresenceJoinRequested_t (337) CSteamID at +0, char[256] at +8
//   P2PSessionState_t          u8 active, u8 connecting, u8 error, u8 relay, ...

#include "steam_link.h"
#include "net_auth.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>

#include "game_state.h"
#include "ini_gate.h"
#include "coop_slots.h"
#include "log.h"
#include "net.h"
#include "overlay.h"

#pragma comment(lib, "ws2_32.lib")

namespace ddc {
namespace {

// ---- the flat API ----------------------------------------------------------

constexpr int kSendReliable = 2;            // k_EP2PSendReliable
constexpr int kHostChannel = 10;            // every guest -> host packet
constexpr int kGuestChannel = 11;           // host -> guest, between two PCs
constexpr int kJoinRequestedCallback = 337; // GameRichPresenceJoinRequested_t
constexpr int kSessionRequestCallback = 1202;
constexpr int kSessionFailCallback = 1203;
constexpr uint32_t kChunk = 60000;

enum : uint8_t { kOpen = 1, kData = 2, kClose = 3, kAck = 4 };
constexpr size_t kHeader = 9;

using AccessorFn = void* (*)();
struct Api {
    void* user = nullptr;
    void* friends = nullptr;
    void* utils = nullptr;
    void* net = nullptr;

    uint64_t (*GetSteamID)(void*) = nullptr;
    bool (*BLoggedOn)(void*) = nullptr;
    bool (*SetRichPresence)(void*, const char*, const char*) = nullptr;
    void (*InviteConnectString)(void*, const char*) = nullptr;
    const char* (*FriendName)(void*, uint64_t) = nullptr;
    bool (*OverlayEnabled)(void*) = nullptr;
    bool (*Send)(void*, uint64_t, const void*, uint32_t, int, int) = nullptr;
    bool (*Available)(void*, uint32_t*, int) = nullptr;
    bool (*Read)(void*, void*, uint32_t, uint32_t*, uint64_t*, int) = nullptr;
    bool (*AcceptSession)(void*, uint64_t) = nullptr;
    bool (*CloseSession)(void*, uint64_t) = nullptr;
    bool (*SessionState)(void*, uint64_t, void*) = nullptr;
    bool (*AllowRelay)(void*, bool) = nullptr;
    void (*RegisterCallback)(void*, int) = nullptr;
};
Api g_api;
AccessorFn g_acc_user = nullptr, g_acc_friends = nullptr, g_acc_utils = nullptr,
           g_acc_net = nullptr;
bool g_resolved = false;
bool g_ready = false;
uint64_t g_me = 0;

template <typename T>
bool Get(HMODULE m, const char* name, T* out) {
    *out = reinterpret_cast<T>(GetProcAddress(m, name));
    if (!*out) Logf("steam: this Steam library has no %s -- Steam joining is off", name);
    return *out != nullptr;
}

bool Resolve() {
    HMODULE m = GetModuleHandleA("steam_api64.dll");
    if (!m) return false;
    bool ok = true;
    ok &= Get(m, "SteamAPI_SteamUser_v021", &g_acc_user);
    ok &= Get(m, "SteamAPI_SteamFriends_v017", &g_acc_friends);
    ok &= Get(m, "SteamAPI_SteamUtils_v010", &g_acc_utils);
    ok &= Get(m, "SteamAPI_SteamNetworking_v006", &g_acc_net);
    ok &= Get(m, "SteamAPI_ISteamUser_GetSteamID", &g_api.GetSteamID);
    ok &= Get(m, "SteamAPI_ISteamUser_BLoggedOn", &g_api.BLoggedOn);
    ok &= Get(m, "SteamAPI_ISteamFriends_SetRichPresence", &g_api.SetRichPresence);
    ok &= Get(m, "SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialogConnectString",
              &g_api.InviteConnectString);
    ok &= Get(m, "SteamAPI_ISteamFriends_GetFriendPersonaName", &g_api.FriendName);
    ok &= Get(m, "SteamAPI_ISteamUtils_IsOverlayEnabled", &g_api.OverlayEnabled);
    ok &= Get(m, "SteamAPI_ISteamNetworking_SendP2PPacket", &g_api.Send);
    ok &= Get(m, "SteamAPI_ISteamNetworking_IsP2PPacketAvailable", &g_api.Available);
    ok &= Get(m, "SteamAPI_ISteamNetworking_ReadP2PPacket", &g_api.Read);
    ok &= Get(m, "SteamAPI_ISteamNetworking_AcceptP2PSessionWithUser", &g_api.AcceptSession);
    ok &= Get(m, "SteamAPI_ISteamNetworking_CloseP2PSessionWithUser", &g_api.CloseSession);
    ok &= Get(m, "SteamAPI_ISteamNetworking_GetP2PSessionState", &g_api.SessionState);
    ok &= Get(m, "SteamAPI_ISteamNetworking_AllowP2PPacketRelay", &g_api.AllowRelay);
    ok &= Get(m, "SteamAPI_RegisterCallback", &g_api.RegisterCallback);
    return ok;
}

// The interfaces exist only once the game has started Steam, so this is retried.
bool Interfaces() {
    g_api.user = g_acc_user();
    g_api.friends = g_acc_friends();
    g_api.utils = g_acc_utils();
    g_api.net = g_acc_net();
    return g_api.user && g_api.friends && g_api.utils && g_api.net;
}

// ---- state -----------------------------------------------------------------

CRITICAL_SECTION g_lock;
bool g_installed = false;   // InstallSteamLink ran (g_lock initialised)
bool g_self_test = false;        // [diag] steam_self_test: both ends are this account
char g_status[256] = "";
char g_refusal[160] = "";

// One relayed stream: the Steam side (who/key/gen) and the local TCP socket.
struct Link {
    bool used = false;
    uint64_t who = 0;
    uint32_t key = 0;
    uint32_t gen = 0;
    int reply = kGuestChannel;   // the channel this guest reads
    SOCKET tcp = INVALID_SOCKET;
    bool tcp_pending = false;    // host: our connect to the game is under way
    bool acked = false;          // guest: the host took our OPEN
    std::string to_tcp, to_steam;
};
constexpr int kMaxLinks = 7;
Link g_links[kMaxLinks];         // host: one per guest; guest: [0] only
bool g_hosting = false;
bool g_friends_can_join = false;
DWORD g_last_session_check = 0;

// Guest side.
uint64_t g_guest_host = 0;
uint32_t g_my_key = 0;
int g_my_channel = kGuestChannel;
uint32_t g_next_gen = 1;
SOCKET g_local = INVALID_SOCKET;
uint16_t g_local_port = 0;
int g_fail_count = 0;

bool g_pending = false;
uint64_t g_pending_host = 0;
char g_pending_pw[64] = {};
bool g_startup_join = false;

const char* NameOf(uint64_t id) {
    const char* other = CurrentRole() == Role::Host ? "a guest" : "the host";
    if (!id || id == g_me || !g_api.FriendName) return other;
    const char* n = g_api.FriendName(g_api.friends, id);
    return n && n[0] ? n : "a Steam friend";
}

// In the log a friend is "Steam friend 1", never by their Steam name: logs are shared
// with the other players and posted in bug reports.
const char* LogName(uint64_t id) {
    static uint64_t seen[16] = {};
    static char names[17][24] = {};
    for (int i = 0; i < 16; ++i) {
        if (seen[i] != id && seen[i]) continue;
        seen[i] = id;
        sprintf_s(names[i], "Steam friend %d", i + 1);
        return names[i];
    }
    strcpy_s(names[16], "a Steam friend");
    return names[16];
}

uint64_t Target(uint64_t who) { return g_self_test ? g_me : who; }

bool SendPacket(uint64_t to, int channel, uint8_t type, uint32_t key, uint32_t gen,
                const void* data, uint32_t n) {
    char buf[kHeader + kChunk];
    buf[0] = static_cast<char>(type);
    memcpy(buf + 1, &key, 4);
    memcpy(buf + 5, &gen, 4);
    if (n) memcpy(buf + kHeader, data, n);
    return g_api.Send(g_api.net, Target(to), buf, static_cast<uint32_t>(kHeader + n),
                      kSendReliable, channel);
}

void CloseTcp(Link& l) {
    if (l.tcp != INVALID_SOCKET) closesocket(l.tcp);
    l.tcp = INVALID_SOCKET;
    l.tcp_pending = false;
    l.to_tcp.clear();
    l.to_steam.clear();
}

void ResetLink(Link& l) {
    CloseTcp(l);
    l = Link{};
}

std::string Hex(const char* s) {
    static const char* d = "0123456789abcdef";
    std::string out;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
        out += d[*p >> 4];
        out += d[*p & 15];
    }
    return out;
}

bool Unhex(const char* s, char* out, size_t cap) {
    size_t n = 0;
    auto v = [](char c) {
        return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
             : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    };
    for (; s[0] && s[1] && s[0] != ' ' && s[0] != '"'; s += 2) {
        const int hi = v(s[0]), lo = v(s[1]);
        if (hi < 0 || lo < 0 || n + 1 >= cap) return false;
        out[n++] = static_cast<char>(hi * 16 + lo);
    }
    out[n] = 0;
    return true;
}

// "+ddcoop_join <id64> [<hex password>]" anywhere in the text.
bool ParseJoin(const char* text, uint64_t* host, char* pw, size_t cap) {
    if (!text) return false;
    const char* at = strstr(text, "+ddcoop_join");
    if (!at) return false;
    at += strlen("+ddcoop_join");
    while (*at == ' ') ++at;
    char* end = nullptr;
    const unsigned long long id = _strtoui64(at, &end, 10);
    if (!end || end == at) return false;
    *host = id;
    pw[0] = 0;
    while (*end == ' ') ++end;
    if (*end && *end != '+' && *end != '-') {
        if (!Unhex(end, pw, cap)) return false;
    }
    return true;
}

void IniFile(char* out, size_t n) {
    GetModuleFileNameA(nullptr, out, static_cast<DWORD>(n));
    char* slash = strrchr(out, '\\');
    if (slash) slash[1] = '\0';
    strncat_s(out, n, "ddcoop.ini", _TRUNCATE);
}

void QueueJoin(uint64_t host, const char* pw, const char* how) {
    EnterCriticalSection(&g_lock);
    g_pending = true;
    g_pending_host = host;
    strncpy_s(g_pending_pw, pw ? pw : "", _TRUNCATE);
    LeaveCriticalSection(&g_lock);
    Logf("steam: a Steam invite was accepted (%s) -- joining when the game can", how);
}

void SetNonBlocking(SOCKET s) {
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    BOOL nd = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nd), sizeof(nd));
}

// ---- moving bytes ----------------------------------------------------------

// The local side of a link: finish its connect, then bytes both ways. Returns
// false when the game closed its side.
bool PumpTcp(Link& l) {
    if (l.tcp == INVALID_SOCKET) return true;
    if (l.tcp_pending) {
        fd_set wr, ex;
        FD_ZERO(&wr); FD_SET(l.tcp, &wr);
        FD_ZERO(&ex); FD_SET(l.tcp, &ex);
        timeval tv{0, 0};
        if (select(0, nullptr, &wr, &ex, &tv) <= 0) return true;
        if (FD_ISSET(l.tcp, &ex)) return false;
        l.tcp_pending = false;
    }
    while (!l.to_tcp.empty()) {
        const int sent = send(l.tcp, l.to_tcp.data(), static_cast<int>(l.to_tcp.size()), 0);
        if (sent == SOCKET_ERROR) {
            if (WSAGetLastError() == WSAEWOULDBLOCK) break;
            return false;
        }
        l.to_tcp.erase(0, static_cast<size_t>(sent));
    }
    char buf[16384];
    for (;;) {
        const int got = recv(l.tcp, buf, sizeof(buf), 0);
        if (got > 0) { l.to_steam.append(buf, got); continue; }
        if (got == 0 || WSAGetLastError() != WSAEWOULDBLOCK) return false;
        break;
    }
    return true;
}

void FlushToSteam(Link& l, int channel) {
    while (!l.to_steam.empty()) {
        const uint32_t n = static_cast<uint32_t>(l.to_steam.size() < kChunk ? l.to_steam.size()
                                                                            : kChunk);
        if (!SendPacket(l.who, channel, kData, l.key, l.gen, l.to_steam.data(), n)) break;
        l.to_steam.erase(0, n);
    }
}

// Every packet waiting on a channel: (sender, type, key, gen, payload).
template <typename Fn>
void ReadChannel(int channel, Fn&& handle) {
    static std::string buf;
    uint32_t size = 0;
    while (g_api.Available(g_api.net, &size, channel)) {
        buf.resize(size ? size : 1);
        uint32_t got = 0;
        uint64_t from = 0;
        if (!g_api.Read(g_api.net, &buf[0], size, &got, &from, channel)) break;
        if (got < kHeader) continue;
        uint32_t key = 0, gen = 0;
        memcpy(&key, buf.data() + 1, 4);
        memcpy(&gen, buf.data() + 5, 4);
        handle(from, static_cast<uint8_t>(buf[0]), key, gen, buf.data() + kHeader, got - kHeader);
    }
}

// Is Steam still in touch with this player? Between two PCs only: on one
// account the "session" is with ourselves and says nothing.
bool SessionBroken(uint64_t who, bool* relay) {
    if (g_self_test || !who) return false;
    unsigned char st[32] = {};
    if (!g_api.SessionState(g_api.net, who, st)) return false;   // nothing yet
    if (relay) *relay = st[3] != 0;
    return st[2] != 0;                                            // m_eP2PSessionError
}

// Self-test only: every game is on this PC, and a guest's key is its process id.
bool ProcessAlive(uint32_t pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    DWORD code = 0;
    const bool alive = GetExitCodeProcess(h, &code) && code == STILL_ACTIVE;
    CloseHandle(h);
    return alive;
}

// ---- host ------------------------------------------------------------------

// THE INVITE CARRIES AN INVITE CODE, NOT THE PASSWORD (2026-12-09, security review; user: "separate
// invite code"). Steam shows the rich-presence "connect" string to every friend, and the password in
// it also opened direct-IP joins. The code is its own generated secret, kept in this host's ini
// ([net] invite_code, so guests rejoining after a restart still have it) and accepted only on
// connections that come through this host's own Steam link (net.cpp HandleAuth).
//
// REPLACED ONCE FOR EVERYBODY IN 1.4.0: "Save a bug report" in 1.2.1 to 1.3.0 packed the ini with
// this code in clear, and those reports are posted publicly. The old key (steam_invite_code) is
// never used again and is deleted here, so an old report's code opens nothing.
char g_invite[32] = {};

void StoreInvite(const char* code) {
    char ini[MAX_PATH] = {};
    IniFile(ini, sizeof(ini));
    strcpy_s(g_invite, code);
    WritePrivateProfileStringA("net", "invite_code", g_invite, ini);
    AuthSetInvite(g_invite);
}

const char* InviteCode() {
    if (!g_invite[0]) {
        char ini[MAX_PATH] = {};
        IniFile(ini, sizeof(ini));
        WritePrivateProfileStringA("net", "steam_invite_code", nullptr, ini);
        DdcIniStr("net", "invite_code", "", g_invite, sizeof(g_invite), ini);
        char test[32] = {};
        if (DdcIniStr("diag", "steam_test_invite_code", "", test, sizeof(test), ini) && test[0]) {
            strcpy_s(g_invite, test);   // DEVELOPER TEST: a known code ([diag], never in a release)
        }
        if (!g_invite[0]) {
            char fresh[32] = {};
            AuthNewCode(fresh, sizeof(fresh));
            StoreInvite(fresh);
            Logf("steam: this game has a new invite code -- Steam invites sent before no longer work");
        }
        AuthSetInvite(g_invite);
    }
    return g_invite;
}

std::string InviteString() {
    char head[64];
    sprintf_s(head, "+ddcoop_join %llu ", static_cast<unsigned long long>(g_me));
    return std::string(head) + Hex(InviteCode());
}

void UpdateRichPresence() {
    if (!g_api.SetRichPresence) return;
    g_api.SetRichPresence(g_api.friends, "connect",
                          g_hosting && g_friends_can_join ? InviteString().c_str() : nullptr);
}

Link* HostLink(uint64_t who, uint32_t key) {
    for (Link& l : g_links) if (l.used && l.who == who && l.key == key) return &l;
    return nullptr;
}

void OpenGameSide(Link& l) {
    char ip[64] = {};
    int port = 0;
    NetTarget(ip, sizeof(ip), &port);
    l.tcp = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (l.tcp == INVALID_SOCKET) return;
    SetNonBlocking(l.tcp);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<u_short>(port));
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    connect(l.tcp, reinterpret_cast<sockaddr*>(&a), sizeof(a));
    l.tcp_pending = true;
}

void HostPacket(uint64_t from, uint8_t type, uint32_t key, uint32_t gen, const char* p,
                uint32_t n) {
    Link* l = HostLink(from, key);
    if (type == kOpen) {
        if (!l) {
            for (Link& k : g_links) if (!k.used) { l = &k; break; }
            if (!l) {
                Logf("steam: %s tried to join through Steam -- the game is full", LogName(from));
                return;
            }
            Logf("steam: %s is joining through Steam", LogName(from));
            // Between PCs one Steam account is one game: a new stream from the
            // same friend means their game restarted, and the old one is dead
            // (Steam's session with them never broke, so nothing else says so).
            if (!g_self_test) {
                for (Link& old : g_links) {
                    if (old.used && &old != l && old.who == from) {
                        Logf("steam: %s came back -- their old link is closed", LogName(from));
                        ResetLink(old);
                    }
                }
            }
        }
        CloseTcp(*l);
        l->used = true;
        l->who = from;
        l->key = key;
        l->gen = gen;
        l->reply = kGuestChannel;
        if (n >= 2) {
            uint16_t ch = 0;
            memcpy(&ch, p, 2);
            l->reply = ch;
        }
        OpenGameSide(*l);
        SendPacket(from, l->reply, kAck, key, gen, nullptr, 0);
        return;
    }
    if (!l || l->gen != gen) {
        // A stream we do not have (we restarted, or it is an old one): tell the
        // guest, whose game then dials again and opens a new one.
        if (type == kData) {
            int reply = kGuestChannel;
            if (l) reply = l->reply;
            SendPacket(from, reply, kClose, key, gen, nullptr, 0);
        }
        return;
    }
    if (type == kData) l->to_tcp.append(p, n);
    else if (type == kClose) {
        Logf("steam: %s left the Steam link", LogName(from));
        ResetLink(*l);
    }
}

void PumpHost() {
    const bool want = CurrentRole() == Role::Host && NetListening() && !NetManuallyOff();
    if (want != g_hosting) {
        g_hosting = want;
        if (want) {
            Logf("steam: hosting through Steam too -- friends can be invited%s",
                 g_self_test ? " (DEVELOPER TEST: both ends are this Steam account)" : "");
        } else {
            for (Link& l : g_links) {
                if (l.used) SendPacket(l.who, l.reply, kClose, l.key, l.gen, nullptr, 0);
                ResetLink(l);
            }
            Logf("steam: no longer hosting through Steam");
        }
        UpdateRichPresence();
    }
    if (!g_hosting) return;
    ReadChannel(kHostChannel, HostPacket);
    const DWORD now = GetTickCount();
    const bool check = now - g_last_session_check >= 1000;
    if (check) g_last_session_check = now;
    for (Link& l : g_links) {
        if (!l.used) continue;
        if (!PumpTcp(l)) {
            SendPacket(l.who, l.reply, kClose, l.key, l.gen, nullptr, 0);
            Logf("steam: the game closed %s's Steam link", LogName(l.who));
            ResetLink(l);
            continue;
        }
        FlushToSteam(l, l.reply);
        if (check && (g_self_test ? !ProcessAlive(l.key) : SessionBroken(l.who, nullptr))) {
            Logf("steam: Steam lost touch with %s", LogName(l.who));
            ResetLink(l);
        }
    }
}

// ---- guest -----------------------------------------------------------------

bool OpenLocalListener() {
    if (g_local != INVALID_SOCKET) return true;
    g_local = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (g_local == INVALID_SOCKET) return false;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    a.sin_port = 0;
    int len = sizeof(a);
    if (bind(g_local, reinterpret_cast<sockaddr*>(&a), sizeof(a)) == SOCKET_ERROR ||
        listen(g_local, 2) == SOCKET_ERROR ||
        getsockname(g_local, reinterpret_cast<sockaddr*>(&a), &len) == SOCKET_ERROR) {
        closesocket(g_local);
        g_local = INVALID_SOCKET;
        return false;
    }
    u_long nb = 1;
    ioctlsocket(g_local, FIONBIO, &nb);
    g_local_port = ntohs(a.sin_port);
    return true;
}

// Only from the main menu: never out of a campaign someone is playing.
bool AtMainMenu() {
    const int s = CurrentGameState();
    return s == 22 || s == 23 || s == 24;
}

void BeginJoin(uint64_t host, const char* pw) {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    if (!host && g_self_test) host = g_me;
    if (host == g_me && !g_self_test) {
        strcpy_s(g_refusal, "That invite is from this Steam account. It has to be accepted "
                            "by a friend, on their own Steam account.");
        Logf("steam: an invite from this same Steam account was ignored");
        return;
    }
    g_refusal[0] = 0;
    if (!OpenLocalListener()) {
        Logf("steam: could not open the local relay port -- join by IP instead");
        return;
    }
    ResetLink(g_links[0]);
    g_guest_host = host;
    g_fail_count = 0;
    char v[32];
    sprintf_s(v, "%llu", static_cast<unsigned long long>(host));
    // A guest restarts once to load the host's campaign; the restart joins again.
    SetEnvironmentVariableA("DD_COOP_STEAM_HOST", v);
    Logf("steam: joining %s through Steam", LogName(host));
    JoinThroughBridge(g_local_port, pw);
}

void GuestPacket(uint64_t from, uint8_t type, uint32_t key, uint32_t gen, const char* p,
                 uint32_t n) {
    Link& l = g_links[0];
    if (Target(from) != Target(g_guest_host) || key != g_my_key || !l.used || gen != l.gen) {
        return;   // another guest's, or a stream we already closed
    }
    if (type == kAck) {
        if (!l.acked) Logf("steam: reached %s through Steam -- checking the password",
                           LogName(g_guest_host));
        l.acked = true;
        g_fail_count = 0;
    } else if (type == kData) {
        l.to_tcp.append(p, n);
    } else if (type == kClose) {
        Logf("steam: %s closed the Steam link", LogName(g_guest_host));
        ResetLink(l);   // our game sees its connection close and dials again
    }
}

void PumpGuest() {
    if (g_pending && g_ready && AtMainMenu() && JoiningIsSafe()) {
        EnterCriticalSection(&g_lock);
        const uint64_t host = g_pending_host;
        char pw[64];
        strcpy_s(pw, g_pending_pw);
        SecureZeroMemory(g_pending_pw, sizeof(g_pending_pw));
        g_pending = false;
        LeaveCriticalSection(&g_lock);
        BeginJoin(host, pw);
        SecureZeroMemory(pw, sizeof(pw));
    }
    if (!g_guest_host || g_local == INVALID_SOCKET) return;
    Link& l = g_links[0];
    // Our own game dialling the relay: a new stream per dial.
    const SOCKET s = accept(g_local, nullptr, nullptr);
    if (s != INVALID_SOCKET) {
        if (l.used) SendPacket(g_guest_host, kHostChannel, kClose, l.key, l.gen, nullptr, 0);
        ResetLink(l);
        SetNonBlocking(s);
        l.used = true;
        l.who = g_guest_host;
        l.key = g_my_key;
        l.gen = g_next_gen++;
        l.tcp = s;
        const uint16_t ch = static_cast<uint16_t>(g_my_channel);
        if (!SendPacket(g_guest_host, kHostChannel, kOpen, l.key, l.gen, &ch, 2)) {
            ++g_fail_count;
            Logf("steam: Steam would not send to %s", LogName(g_guest_host));
            ResetLink(l);
            return;
        }
    }
    ReadChannel(g_my_channel, GuestPacket);
    if (!l.used) return;
    if (!PumpTcp(l)) {
        SendPacket(g_guest_host, kHostChannel, kClose, l.key, l.gen, nullptr, 0);
        ResetLink(l);
        return;
    }
    FlushToSteam(l, kHostChannel);
    const DWORD now = GetTickCount();
    if (now - g_last_session_check >= 1000) {
        g_last_session_check = now;
        bool relay = false;
        if (SessionBroken(g_guest_host, &relay)) {
            ++g_fail_count;
            Logf("steam: Steam lost touch with %s", LogName(g_guest_host));
            ResetLink(l);
        } else if (l.acked) {
            static bool said = false;
            if (!said) {
                said = true;
                if (!g_self_test) Logf("steam: the link to %s %s", LogName(g_guest_host),
                                       relay ? "goes through Valve's relay network"
                                             : "is direct (Steam found a route)");
            }
        }
    }
}

// ---- Steam's callbacks -------------------------------------------------------

// Laid out like Steamworks' CCallbackBase, which SteamAPI_RegisterCallback and
// the game's own SteamAPI_RunCallbacks call through. Same declarations in the
// same order, so MSVC gives it the same vtable.
class Callback {
public:
    Callback(void (*fn)(void*), int size) : fn_(fn), size_(size) {}
    virtual void Run(void* param) { fn_(param); }
    virtual void Run(void* param, bool, uint64_t) { Run(param); }
    virtual int GetCallbackSizeBytes() { return size_; }
    uint8_t m_nCallbackFlags = 0;
    int m_iCallback = 0;
private:
    void (*fn_)(void*);
    int size_;
};

void OnJoinRequested(void* param) {
    char connect[257] = {};
    memcpy(connect, static_cast<char*>(param) + 8, 256);
    uint64_t host = 0;
    char pw[64] = {};
    if (ParseJoin(connect, &host, pw, sizeof(pw))) QueueJoin(host, pw, "from Steam");
    SecureZeroMemory(pw, sizeof(pw));
    SecureZeroMemory(connect, sizeof(connect));
}

// Someone sent us P2P packets for the first time: take them only while hosting.
// The rest is the password's job, as for any connection.
void OnSessionRequest(void* param) {
    uint64_t who = 0;
    memcpy(&who, param, 8);
    if (g_hosting) g_api.AcceptSession(g_api.net, who);
}

void OnSessionFail(void* param) {
    uint64_t who = 0;
    memcpy(&who, param, 8);
    const uint8_t err = static_cast<uint8_t*>(param)[8];
    EnterCriticalSection(&g_lock);
    for (Link& l : g_links) {
        if (l.used && l.who == who) {
            Logf("steam: Steam could not keep a link to %s (error %u)", LogName(who), err);
            if (CurrentRole() == Role::Guest) ++g_fail_count;
            ResetLink(l);
        }
    }
    LeaveCriticalSection(&g_lock);
}

bool BecomeReady() {
    static bool usable = false;
    if (!g_resolved) {
        if (!GetModuleHandleA("steam_api64.dll")) return false;
        g_resolved = true;
        usable = Resolve();
        if (!usable) Logf("steam: Steam is not available -- joining by IP only");
    }
    if (!usable) return false;
    static DWORD last_try = 0;
    const DWORD now = GetTickCount();
    if (last_try && now - last_try < 1000) return false;
    last_try = now;
    if (!Interfaces() || !g_api.BLoggedOn(g_api.user)) return false;
    g_me = g_api.GetSteamID(g_api.user);
    g_api.AllowRelay(g_api.net, true);
    g_api.RegisterCallback(new Callback(OnJoinRequested, 8 + 256), kJoinRequestedCallback);
    g_api.RegisterCallback(new Callback(OnSessionRequest, 8), kSessionRequestCallback);
    g_api.RegisterCallback(new Callback(OnSessionFail, 16), kSessionFailCallback);
    // A guest's own channel: unique per process on one account, so several test
    // guests never read each other's packets; between PCs any value would do.
    g_my_key = g_self_test ? GetCurrentProcessId()
                           : GetCurrentProcessId() ^ (GetTickCount() << 12) ^ 0x5D1C0000u;
    g_my_channel = g_self_test ? 20 + static_cast<int>(GetCurrentProcessId() % 200) : kGuestChannel;
    g_ready = true;
    Logf("steam: ready -- invites and \"Join Game\" go through Steam%s",
         g_self_test ? " (DEVELOPER TEST: both ends are this Steam account)" : "");
    return true;
}

void UpdateStatus() {
    char s[256] = "";
    if (g_refusal[0]) {
        strcpy_s(s, g_refusal);
    } else if (g_pending) {
        sprintf_s(s, "A Steam invite from %s is waiting -- return to the main menu to accept it.",
                  NameOf(g_pending_host));
    } else if (g_guest_host && CurrentRole() == Role::Guest) {
        const Link& l = g_links[0];
        if (l.acked) sprintf_s(s, "Connected to %s through Steam.", NameOf(g_guest_host));
        else if (g_fail_count) sprintf_s(s, "Could not reach %s through Steam yet -- trying again.",
                                         NameOf(g_guest_host));
        else sprintf_s(s, "Joining %s through Steam ...", NameOf(g_guest_host));
    } else if (g_hosting) {
        int n = 0;
        for (const Link& l : g_links) n += l.used ? 1 : 0;
        if (n) sprintf_s(s, "%d player%s connected through Steam.", n, n == 1 ? "" : "s");
    }
    strcpy_s(g_status, s);
}

}  // namespace

void InstallSteamLink() {
    InitializeCriticalSection(&g_lock);
    g_installed = true;
    char ini[MAX_PATH] = {};
    IniFile(ini, sizeof(ini));
    g_self_test = DdcIniInt("diag", "steam_self_test", 0, ini) != 0;
    g_friends_can_join = DdcIniInt("ui", "steam_friends_can_join", 0, ini) != 0;

    // Started by Steam with an invite, or restarted after one.
    uint64_t host = 0;
    char pw[64] = {};
    if (ParseJoin(GetCommandLineA(), &host, pw, sizeof(pw))) {
        QueueJoin(host, pw, "the game was started from an invite");
        g_startup_join = true;
    } else {
        char v[32] = {};
        if (GetEnvironmentVariableA("DD_COOP_STEAM_HOST", v, sizeof(v)) && v[0]) {
            DdcReadPassword(pw, sizeof(pw), ini);
            QueueJoin(_strtoui64(v, nullptr, 10), pw, "the game restarted to load the campaign");
            g_startup_join = true;
        } else if (g_self_test && DdcIniInt("diag", "steam_test_join", 0, ini)) {
            DdcReadPassword(pw, sizeof(pw), ini);
            QueueJoin(0, pw, "DEVELOPER TEST");
            g_startup_join = true;
        }
    }
    SecureZeroMemory(pw, sizeof(pw));
}

void PumpSteamLink() {
    static bool busy = false;
    if (busy) return;
    busy = true;
    if (!g_ready) BecomeReady();
    if (g_ready) {
        EnterCriticalSection(&g_lock);
        PumpHost();
        PumpGuest();
        LeaveCriticalSection(&g_lock);
    }
    UpdateStatus();
    busy = false;
}

bool SteamLinkReady() { return g_ready; }

bool SteamInviteFriends() {
    if (!g_ready || !g_hosting) return false;
    if (!g_api.OverlayEnabled(g_api.utils)) return false;
    g_api.InviteConnectString(g_api.friends, InviteString().c_str());
    Logf("steam: opened Steam's invite dialog");
    return true;
}

bool SteamInviteText(char* out, size_t cap) {
    if (!g_ready || !g_hosting || !out || !cap) return false;
    strncpy_s(out, cap, InviteString().c_str(), _TRUNCATE);
    return true;
}

void SteamNewInviteCode() {
    InviteCode();
    char fresh[32] = {};
    AuthNewCode(fresh, sizeof(fresh));
    StoreInvite(fresh);
    if (g_ready) UpdateRichPresence();
    Logf("steam: a new invite code was made -- Steam invites sent before no longer work");
}

void SteamSetFriendsCanJoin(bool on) {
    g_friends_can_join = on;
    char ini[MAX_PATH] = {};
    IniFile(ini, sizeof(ini));
    WritePrivateProfileStringA("ui", "steam_friends_can_join", on ? "1" : "0", ini);
    if (g_ready) UpdateRichPresence();
}

bool SteamFriendsCanJoin() { return g_friends_can_join; }

bool SteamLinkOwnsLocalPort(uint16_t port) {
    if (!port || !g_installed) return false;
    InviteCode();   // the host's invite secret, loaded even before the first invite this run
    bool mine = false;
    EnterCriticalSection(&g_lock);
    for (const Link& l : g_links) {
        if (!l.used || l.tcp == INVALID_SOCKET) continue;
        sockaddr_in a{};
        int len = sizeof(a);
        if (getsockname(l.tcp, reinterpret_cast<sockaddr*>(&a), &len) == 0 && ntohs(a.sin_port) == port) {
            mine = true;
            break;
        }
    }
    LeaveCriticalSection(&g_lock);
    return mine;
}

bool SteamJoinFromText(const char* text) {
    uint64_t host = 0;
    char pw[64] = {};
    if (!ParseJoin(text, &host, pw, sizeof(pw)) || !host) return false;
    QueueJoin(host, pw, "pasted invite");
    SecureZeroMemory(pw, sizeof(pw));
    return true;
}

bool SteamJoinPendingAtStartup() { return g_startup_join; }

bool SteamGuestActive() { return g_guest_host != 0 || g_pending; }

void SteamLinkStop() {
    g_refusal[0] = 0;
    if (!g_guest_host && !g_pending) return;
    EnterCriticalSection(&g_lock);
    Link& l = g_links[0];
    if (l.used && g_ready) SendPacket(g_guest_host, kHostChannel, kClose, l.key, l.gen, nullptr, 0);
    if (g_ready && !g_self_test && g_guest_host) g_api.CloseSession(g_api.net, g_guest_host);
    g_pending = false;
    g_guest_host = 0;
    for (Link& k : g_links) ResetLink(k);
    LeaveCriticalSection(&g_lock);
    SetEnvironmentVariableA("DD_COOP_STEAM_HOST", nullptr);
    Logf("steam: stopped joining through Steam");
}

const char* SteamLinkStatus() { return g_status; }

}  // namespace ddc
