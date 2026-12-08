# A second Steam identity on this PC (anonymous game-server login) speaking the
# mod's steam_link packet format, so release games can be tested in their normal
# (non-test) Steam mode against a genuinely different SteamID.
#
#   A: a release GUEST started with "+ddcoop_join <this id> <pw hex>" sends here;
#      each stream is relayed to the host game's TCP port   (guest-side code under test)
#   B: a game that joins by IP 127.0.0.1:<b_port> is relayed to the HOST game
#      over Steam P2P (host's own SteamID)                   (host-side code under test)
#
#   python steam_bridge.py <user steamid64> <host tcp port> <b listen port> <seconds>
# cwd = a DD win64 folder (steam_appid.txt + steam_api64.dll).
import ctypes, os, select, socket, struct, sys, time
from ctypes import c_void_p, c_uint64, c_uint32, c_uint16, c_int, c_bool, c_char_p

USER = int(sys.argv[1]); HOST_PORT = int(sys.argv[2]); B_PORT = int(sys.argv[3]); SECS = float(sys.argv[4])
OUT = os.path.dirname(os.path.abspath(__file__))
dll = ctypes.CDLL(os.path.join(os.getcwd(), "steam_api64.dll"))
def fn(name, res, *args):
    f = getattr(dll, name); f.restype = res; f.argtypes = list(args); return f
def log(*a): print(time.strftime("%H:%M:%S"), *a, flush=True)

assert fn("SteamInternal_GameServer_Init", c_bool, c_uint32, c_uint16, c_uint16, c_uint16, c_int, c_char_p)(
    0, 0, 27115, 27116, 2, b"1.0.0.0"), "game server init failed"
gs = fn("SteamAPI_SteamGameServer_v014", c_void_p)()
fn("SteamAPI_ISteamGameServer_SetProduct", None, c_void_p, c_char_p)(gs, b"262060")
fn("SteamAPI_ISteamGameServer_SetDedicatedServer", None, c_void_p, c_bool)(gs, True)
fn("SteamAPI_ISteamGameServer_LogOnAnonymous", None, c_void_p)(gs)
runcb = fn("SteamGameServer_RunCallbacks", None)
t = time.time()
while not fn("SteamAPI_ISteamGameServer_BLoggedOn", c_bool, c_void_p)(gs) and time.time() - t < 30:
    runcb(); time.sleep(0.1)
ME = fn("SteamAPI_ISteamGameServer_GetSteamID", c_uint64, c_void_p)(gs)
open(os.path.join(OUT, "bridge_id.txt"), "w").write(str(ME))
log("bridge logged on as a second Steam identity (type %d)" % ((ME >> 52) & 0xF))
net = fn("SteamAPI_SteamGameServerNetworking_v006", c_void_p)()
send_ = fn("SteamAPI_ISteamNetworking_SendP2PPacket", c_bool, c_void_p, c_uint64, c_void_p, c_uint32, c_int, c_int)
avail = fn("SteamAPI_ISteamNetworking_IsP2PPacketAvailable", c_bool, c_void_p, ctypes.POINTER(c_uint32), c_int)
read = fn("SteamAPI_ISteamNetworking_ReadP2PPacket", c_bool, c_void_p, c_void_p, c_uint32, ctypes.POINTER(c_uint32), ctypes.POINTER(c_uint64), c_int)
accept = fn("SteamAPI_ISteamNetworking_AcceptP2PSessionWithUser", c_bool, c_void_p, c_uint64)
state = fn("SteamAPI_ISteamNetworking_GetP2PSessionState", c_bool, c_void_p, c_uint64, c_void_p)

OPEN, DATA, CLOSE, ACK = 1, 2, 3, 4
def pkt(t, key, gen, payload=b""): return struct.pack("<BII", t, key, gen) + payload
def send(ch, data):
    for i in range(0, max(len(data), 1), 60000):
        pass
    return send_(net, USER, data, len(data), 2, ch)

def packets(ch):
    size = c_uint32(0)
    while avail(net, ctypes.byref(size), ch):
        buf = ctypes.create_string_buffer(size.value + 1); got = c_uint32(0); frm = c_uint64(0)
        if not read(net, buf, size.value, ctypes.byref(got), ctypes.byref(frm), ch): break
        raw = buf.raw[:got.value]
        if len(raw) >= 9:
            t_, k, g = struct.unpack("<BII", raw[:9]); yield frm.value, t_, k, g, raw[9:]

a_streams = {}   # key -> dict(sock, gen, reply, out)
b_listen = socket.socket(); b_listen.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
b_listen.bind(("127.0.0.1", B_PORT)); b_listen.listen(2); b_listen.setblocking(False)
b = None         # dict(sock, key, gen, out, acked)
b_gen = 0
counts = {"a_in": 0, "a_out": 0, "b_in": 0, "b_out": 0}
end = time.time() + SECS; last_acc = 0; last_state = None

def close_a(k, why, tell=True):
    s = a_streams.pop(k, None)
    if not s: return
    try: s["sock"].close()
    except OSError: pass
    if tell: send(s["reply"], pkt(CLOSE, k, s["gen"]))
    log("A: stream %08x closed (%s)" % (k, why))

while time.time() < end:
    runcb()
    now = time.time()
    if now - last_acc > 1:
        last_acc = now; accept(net, USER)
        st = (ctypes.c_ubyte * 32)()
        if state(net, USER, st):
            cur = tuple(st[:4])
            if cur != last_state:
                last_state = cur
                log("Steam session with the user account: active=%d connecting=%d error=%d relay=%d" % cur)
    # ---- A: guests' streams arriving over Steam -> host game's TCP ----
    for frm, t_, k, g, p in packets(10):
        if t_ == OPEN:
            close_a(k, "reopened", tell=False)
            reply = struct.unpack("<H", p[:2])[0] if len(p) >= 2 else 11
            s = socket.create_connection(("127.0.0.1", HOST_PORT)); s.setblocking(False)
            s.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            a_streams[k] = {"sock": s, "gen": g, "reply": reply, "out": b""}
            send(reply, pkt(ACK, k, g))
            log("A: a release guest opened stream %08x gen %d (reply channel %d) -> host game" % (k, g, reply))
        elif k in a_streams and a_streams[k]["gen"] == g:
            if t_ == DATA: a_streams[k]["out"] += p; counts["a_in"] += len(p)
            elif t_ == CLOSE: close_a(k, "the guest closed it", tell=False)
    for k in list(a_streams):
        s = a_streams[k]
        try:
            if s["out"]:
                n = s["sock"].send(s["out"]); s["out"] = s["out"][n:]
            while True:
                d = s["sock"].recv(16384)
                if not d: close_a(k, "the host game closed it"); break
                for i in range(0, len(d), 60000):
                    send(s["reply"], pkt(DATA, k, s["gen"], d[i:i + 60000]))
                counts["a_out"] += len(d)
        except BlockingIOError:
            pass
        except OSError as e:
            close_a(k, "socket error %s" % e)
    # ---- B: a game joining by IP here -> host game over Steam ----
    try:
        c, _ = b_listen.accept()
        c.setblocking(False); c.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        if b:
            send(10, pkt(CLOSE, b["key"], b["gen"])); b["sock"].close()
        b_gen += 1
        b = {"sock": c, "key": 0xB000 + os.getpid(), "gen": b_gen, "out": b"", "acked": False}
        send(10, pkt(OPEN, b["key"], b["gen"], struct.pack("<H", 11)))
        log("B: a game dialled in -- opening stream gen %d to the host over Steam" % b_gen)
    except BlockingIOError:
        pass
    for frm, t_, k, g, p in packets(11):
        if not b or k != b["key"] or g != b["gen"]: continue
        if t_ == ACK:
            b["acked"] = True; log("B: the HOST GAME accepted the Steam stream (ACK)")
        elif t_ == DATA: b["out"] += p; counts["b_in"] += len(p)
        elif t_ == CLOSE:
            log("B: the host closed the stream"); b["sock"].close(); b = None
    if b:
        try:
            if b["out"]:
                n = b["sock"].send(b["out"]); b["out"] = b["out"][n:]
            while True:
                d = b["sock"].recv(16384)
                if not d:
                    send(10, pkt(CLOSE, b["key"], b["gen"])); b["sock"].close(); b = None
                    log("B: the joining game closed its side"); break
                for i in range(0, len(d), 60000):
                    send(10, pkt(DATA, b["key"], b["gen"], d[i:i + 60000]))
                counts["b_out"] += len(d)
        except BlockingIOError:
            pass
        except OSError as e:
            log("B: socket error", e); b = None
    time.sleep(0.005)
log("bridge done -- bytes relayed:", counts)
fn("SteamGameServer_Shutdown", None)()
