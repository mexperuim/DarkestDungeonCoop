# Two processes on ONE Steam account: which Steam P2P interfaces carry data between them?
# usage (cwd = a DD win64 folder, for steam_appid.txt + steam_api64.dll):
#   python steam_self.py host|guest <seconds>
import ctypes, sys, time, os

role = sys.argv[1]
secs = float(sys.argv[2]) if len(sys.argv) > 2 else 20
dll = ctypes.CDLL(os.path.join(os.getcwd(), "steam_api64.dll"))
c_void_p, c_uint64, c_uint32, c_int, c_bool = ctypes.c_void_p, ctypes.c_uint64, ctypes.c_uint32, ctypes.c_int, ctypes.c_bool

def fn(name, res, *args):
    f = getattr(dll, name); f.restype = res; f.argtypes = list(args); return f

init = fn("SteamAPI_Init", c_bool)
run = fn("SteamAPI_RunCallbacks", None)
if not init():
    print(role, "SteamAPI_Init failed"); sys.exit(1)
user = fn("SteamAPI_SteamUser_v021", c_void_p)()
me = fn("SteamAPI_ISteamUser_GetSteamID", c_uint64, c_void_p)(user)
print(role, "steam ok, id ends", me % 10000, flush=True)

# old ISteamNetworking (Menace's)
net = fn("SteamAPI_SteamNetworking_v006", c_void_p)()
send_old = fn("SteamAPI_ISteamNetworking_SendP2PPacket", c_bool, c_void_p, c_uint64, c_void_p, c_uint32, c_int, c_int)
avail_old = fn("SteamAPI_ISteamNetworking_IsP2PPacketAvailable", c_bool, c_void_p, ctypes.POINTER(c_uint32), c_int)
read_old = fn("SteamAPI_ISteamNetworking_ReadP2PPacket", c_bool, c_void_p, c_void_p, c_uint32, ctypes.POINTER(c_uint32), ctypes.POINTER(c_uint64), c_int)
fn("SteamAPI_ISteamNetworking_AllowP2PPacketRelay", c_bool, c_void_p, c_bool)(net, True)

# ISteamNetworkingMessages
msgs = fn("SteamAPI_SteamNetworkingMessages_SteamAPI_v002", c_void_p)()
id_clear = fn("SteamAPI_SteamNetworkingIdentity_Clear", None, c_void_p)
id_set = fn("SteamAPI_SteamNetworkingIdentity_SetSteamID64", None, c_void_p, c_uint64)
send_m = fn("SteamAPI_ISteamNetworkingMessages_SendMessageToUser", c_int, c_void_p, c_void_p, c_void_p, c_uint32, c_int, c_int)
recv_m = fn("SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel", c_int, c_void_p, c_int, ctypes.POINTER(c_void_p), c_int)
accept_m = fn("SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser", c_bool, c_void_p, c_void_p)
release = fn("SteamAPI_SteamNetworkingMessage_t_Release", None, c_void_p)
ident = ctypes.create_string_buffer(256)
id_clear(ident); id_set(ident, me)

out_ch, in_ch = (11, 10) if role == "host" else (10, 11)
got_old = got_m = 0
sent_m_res = None
end = time.time() + secs
n = 0
while time.time() < end:
    n += 1
    payload = ("%s-%d" % (role, n)).encode()
    send_old(net, me, payload, len(payload), 2, out_ch)
    r = send_m(msgs, ident, payload, len(payload), 8, out_ch)
    if sent_m_res is None or r != 1: sent_m_res = r
    accept_m(msgs, ident)
    run()
    size = c_uint32(0)
    while avail_old(net, ctypes.byref(size), in_ch):
        buf = ctypes.create_string_buffer(size.value + 1); got = c_uint32(0); rem = c_uint64(0)
        if read_old(net, buf, size.value, ctypes.byref(got), ctypes.byref(rem), in_ch):
            if got_old == 0: print(role, "OLD API got:", buf.raw[:got.value], flush=True)
            got_old += 1
    arr = (c_void_p * 16)()
    k = recv_m(msgs, in_ch, arr, 16)
    for i in range(max(k, 0)):
        p = ctypes.cast(arr[i], ctypes.POINTER(c_void_p))
        data = ctypes.string_at(p[0], ctypes.cast(arr[i], ctypes.POINTER(c_int))[2])
        if got_m == 0: print(role, "MESSAGES got:", data, flush=True)
        got_m += 1
        release(arr[i])
    time.sleep(0.2)
print(role, "done: old API received", got_old, "| Messages received", got_m, "| last Messages send result", sent_m_res, flush=True)
