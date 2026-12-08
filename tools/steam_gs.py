# One PC, two Steam identities: the user account, and an anonymous game-server login.
#   python steam_gs.py gs <seconds>      (prints its SteamID to gs_id.txt)
#   python steam_gs.py user <seconds>    (reads gs_id.txt, sends to it)
# cwd = a DD win64 folder (steam_appid.txt + steam_api64.dll).
import ctypes, sys, time, os
from ctypes import c_void_p, c_uint64, c_uint32, c_uint16, c_int, c_bool, c_char_p, c_float

role = sys.argv[1]
secs = float(sys.argv[2])
ID_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "gs_id.txt")
dll = ctypes.CDLL(os.path.join(os.getcwd(), "steam_api64.dll"))
def fn(name, res, *args):
    f = getattr(dll, name); f.restype = res; f.argtypes = list(args); return f

if role == "gs":
    ok = fn("SteamInternal_GameServer_Init", c_bool, c_uint32, c_uint16, c_uint16, c_uint16, c_int, c_char_p)(
        0, 0, 27015, 27016, 2, b"1.0.0.0")
    print("gs init", ok, flush=True)
    if not ok: sys.exit(1)
    gs = fn("SteamAPI_SteamGameServer_v014", c_void_p)()
    fn("SteamAPI_ISteamGameServer_SetProduct", None, c_void_p, c_char_p)(gs, b"262060")
    fn("SteamAPI_ISteamGameServer_SetDedicatedServer", None, c_void_p, c_bool)(gs, True)
    fn("SteamAPI_ISteamGameServer_LogOnAnonymous", None, c_void_p)(gs)
    runcb = fn("SteamGameServer_RunCallbacks", None)
    logged = fn("SteamAPI_ISteamGameServer_BLoggedOn", c_bool, c_void_p)
    t = time.time()
    while not logged(gs) and time.time() - t < 30:
        runcb(); time.sleep(0.1)
    me = fn("SteamAPI_ISteamGameServer_GetSteamID", c_uint64, c_void_p)(gs)
    print("gs logged on", logged(gs), "id type", me >> 52, flush=True)
    open(ID_FILE, "w").write(str(me))
    net = fn("SteamAPI_SteamGameServerNetworking_v006", c_void_p)()
else:
    if not fn("SteamAPI_Init", c_bool)(): print("user init failed"); sys.exit(1)
    runcb = fn("SteamAPI_RunCallbacks", None)
    me = fn("SteamAPI_ISteamUser_GetSteamID", c_uint64, c_void_p)(fn("SteamAPI_SteamUser_v021", c_void_p)())
    net = fn("SteamAPI_SteamNetworking_v006", c_void_p)()
    # what this PC can reach of Valve's relay network
    utils = fn("SteamAPI_SteamNetworkingUtils_SteamAPI_v004", c_void_p)()
    fn("SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess", None, c_void_p)(utils)
    status = fn("SteamAPI_ISteamNetworkingUtils_GetRelayNetworkStatus", c_int, c_void_p, c_void_p)
    buf = ctypes.create_string_buffer(512)
    t = time.time(); avail = 0
    while time.time() - t < 15:
        runcb(); avail = status(utils, buf)
        if avail == 100: break
        time.sleep(0.3)
    print("relay network availability", avail, "(100 = online)", flush=True)
    getpops = fn("SteamAPI_ISteamNetworkingUtils_GetPOPList", c_int, c_void_p, ctypes.POINTER(c_uint32), c_int)
    ping = fn("SteamAPI_ISteamNetworkingUtils_GetPingToDataCenter", c_int, c_void_p, c_uint32, ctypes.POINTER(c_uint32))
    pops = (c_uint32 * 64)(); n = getpops(utils, pops, 64)
    res = []
    for i in range(n):
        via = c_uint32(0); p = ping(utils, pops[i], ctypes.byref(via))
        if p > 0:
            code = pops[i].to_bytes(4, "big").lstrip(b"\0").decode("ascii", "replace")
            res.append((p, code))
    res.sort()
    print("relay sites reachable:", len(res), "of", n, "| nearest:", res[:4], flush=True)
    t = time.time()
    while not os.path.exists(ID_FILE) and time.time() - t < 40: time.sleep(0.5)
    other = int(open(ID_FILE).read())
    open(ID_FILE.replace("gs_id", "user_id"), "w").write(str(me))

send = fn("SteamAPI_ISteamNetworking_SendP2PPacket", c_bool, c_void_p, c_uint64, c_void_p, c_uint32, c_int, c_int)
avail_ = fn("SteamAPI_ISteamNetworking_IsP2PPacketAvailable", c_bool, c_void_p, ctypes.POINTER(c_uint32), c_int)
read = fn("SteamAPI_ISteamNetworking_ReadP2PPacket", c_bool, c_void_p, c_void_p, c_uint32, ctypes.POINTER(c_uint32), ctypes.POINTER(c_uint64), c_int)
accept = fn("SteamAPI_ISteamNetworking_AcceptP2PSessionWithUser", c_bool, c_void_p, c_uint64)
state = fn("SteamAPI_ISteamNetworking_GetP2PSessionState", c_bool, c_void_p, c_uint64, c_void_p)

if role == "gs":
    UF = ID_FILE.replace("gs_id", "user_id"); t = time.time()
    while not os.path.exists(UF) and time.time() - t < 60: runcb(); time.sleep(0.2)
    other = int(open(UF).read()) if os.path.exists(UF) else 0
got = 0; peer = other; end = time.time() + secs; n = 0; last = None
while time.time() < end:
    runcb(); n += 1
    if peer:
        accept(net, peer)
        send(net, peer, ("%s-%d" % (role, n)).encode(), 8, 2, 0)
    size = c_uint32(0)
    while avail_(net, ctypes.byref(size), 0):
        b = ctypes.create_string_buffer(size.value + 1); g = c_uint32(0); r = c_uint64(0)
        if read(net, b, size.value, ctypes.byref(g), ctypes.byref(r), 0):
            if not got: print(role, "first packet from id type", r.value >> 52, b.raw[:g.value], flush=True)
            got += 1; peer = peer or r.value
    if peer:
        st = (ctypes.c_ubyte * 32)()
        if state(net, peer, st):
            cur = (st[0], st[1], st[2], st[3])
            if cur != last: print(role, "session active/connecting/error/relay =", cur, flush=True); last = cur
    time.sleep(0.2)
print(role, "done, received", got, flush=True)
if role == "gs": fn("SteamGameServer_Shutdown", None)()
