"""Players who come back keep their number, and with it their team and heroes.

    python tools\\return_test.py            all, in one session (host, two guests on H and M)
    python tools\\return_test.py swapped    both guests restart, the second one is back first
    python tools\\return_test.py dead       a guest is back before the host noticed its old link was dead
    python tools\\return_test.py new        somebody new joins while Player 2 is away, then Player 2 returns
    python tools\\return_test.py hostkill   the host's game is killed, the guests stay and find it again
    python tools\\return_test.py hostquit   the host's game is closed like a window, the guests start in reverse order
    python tools\\return_test.py full       every place is kept: somebody new is refused, the host frees one
"""
import ctypes
import os
import re
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import camp_test as t  # noqa: E402
import coop  # noqa: E402

SLOT = {"guest": coop.GUEST_SLOT, "guest2": coop.GUEST2_SLOT, "guest3": coop.GUEST3_SLOT}
IS = r"the host says this game is Player %d"
FLAGS = dict(panel_autoplay=0, test_same_player=0)


def key(role, value=None):
    ini = os.path.join(coop.win64(coop.install_for(role)), "ddcoop.ini")
    if value is not None:
        coop.ini_set(coop.install_for(role), "net", player_key=value)
    return (re.findall(r"^player_key=(\w*)", open(ini, encoding="utf-8", errors="replace").read(), re.M) or [""])[0]


def back(role, player, **flags):
    coop.launch(role, SLOT[role], flags_override=dict(FLAGS, **flags))
    t.expect(t.wait(role, r"the host says this game is ", 120) and t.wait(role, IS % player, 1),
             "%s is Player %d" % (role, player))


def start():
    r = subprocess.run([t.PY, os.path.join(t.HERE, "coop.py"), "session", "--three", "--teams", "HHM", "--no-shot"],
                       capture_output=True, text=True)
    if "session ready" not in r.stdout:
        raise SystemExit("no session:\n" + r.stdout[-400:])
    t.expect(t.wait("guest", IS % 2, 5) and t.wait("guest2", IS % 3, 5), "guest is Player 2, guest2 is Player 3")
    t.expect(key("guest") != key("guest2") and len(key("guest")) == 32, "each install has its own number")
    t.expect(key("guest") not in t.log("host") + t.log("guest"), "which is in no log")


def swapped():
    coop.kill_all("guest")
    coop.kill_all("guest2")
    t.expect(t.wait("host", r"Player 2 lost", 30) and t.wait("host", r"Player 3 lost", 30), "the host lost both")
    back("guest2", 3)
    back("guest", 2)
    t.expect(coop.into_campaign("guest") and coop.into_campaign("guest2"), "both are in the dungeon again")
    teams = re.findall(r"seats: .*Player \d.* on (?:Monsters|Heroes).*", t.log("host"))
    print("       ", teams[-3:])


def suspend(pid, stop):
    h = ctypes.windll.kernel32.OpenProcess(0x0800, False, pid)      # PROCESS_SUSPEND_RESUME
    (ctypes.windll.ntdll.NtSuspendProcess if stop else ctypes.windll.ntdll.NtResumeProcess)(h)
    ctypes.windll.kernel32.CloseHandle(h)


def dead():
    """The guest's process is frozen (its link stays open and silent), and another install
    with the same number on the same PC stands in for the same player starting again."""
    exe = os.path.join(coop.win64(coop.install_for("guest")), "Darkest.exe").lower()
    pid = next(p for p, path in coop.running() if path.lower() == exe)
    coop.kill_all("guest3")
    own = key("guest3")
    suspend(pid, True)
    try:
        key("guest3", key("guest"))
        back("guest3", 2, test_same_player=1)
        t.expect(t.wait("host", r"Player 2 lost \(the same player has connected again\)", 5), "the dead link is closed")
    finally:
        suspend(pid, False)
        coop.kill_all("guest3")
        coop.kill_all("guest")
        coop.ini_set(coop.install_for("guest3"), "diag", test_same_player=0)
        key("guest3", own)
    t.expect(t.wait("host", r"Player 2 lost \((?!the same)", 30), "the stand-in has left")


def new():                  # before `full`: there guest3 gets a place of its own
    coop.kill_all("guest")
    back("guest3", 4)
    back("guest", 2)
    coop.kill_all("guest3")
    t.expect(t.wait("host", r"Player 4 lost", 30), "guest3 has left")


def owners():
    """Who the host says each hero belongs to, from its [players] line."""
    return dict(x.split(":") for x in coop.kept_players().get("heroes", "").split()[3:])


def host_again():
    want = owners()
    coop.launch("host", coop.HOST_SLOT)
    t.expect(t.wait("host", "remote input ON", 180) and coop.into_campaign("host"), "the host is back in the campaign")
    return want


def after_host(want):
    t.expect(t.wait("host", r"the heroes are whose they were before", 30), "the host remembers the heroes")
    for role in ("guest", "guest2"):
        t.expect(coop.into_campaign(role), "%s is in the campaign" % role)
    time.sleep(5)
    t.expect(owners() == want, "the same heroes for everyone: %s" % want)
    seat = {g: str({"Host": 0}.get(who, int(who[-1]) - 1 if who[-1].isdigit() else -1))
            for g, who in re.findall(r"seats: unit guid=(\d+) -> (Host|Player \d)", t.log("host"))}
    here = {g: p if p in "012" else "0" for g, p in want.items()}      # the host plays an away player's
    t.expect({g: seat.get(g) for g in want} == here, "and they play them: %s" % seat)
    teams = re.findall(r"seats: teams -- (.*)", t.log("host"))[-1]
    t.expect("Player 2 Heroes, Player 3 Monsters" in teams, "teams as before")


def hostkill():
    before = owners()
    t.do("host", "click 23 21", "sleep 700", "click 30 123", "sleep 900", "click 64 192", "sleep 900")
    t.expect(owners() != before, "the host passed a hero in the panel: %s -> %s" % (before, owners()))
    n = {r: len(re.findall(IS % p, t.log(r))) for r, p in (("guest", 2), ("guest2", 3))}
    coop.kill_all("host")
    want = host_again()
    t.expect(t.wait("guest", IS % 2, 60, n["guest"] + 1), "guest is Player 2 again")
    t.expect(t.wait("guest2", IS % 3, 60, n["guest2"] + 1), "guest2 is Player 3 again")
    after_host(want)


def close_window(role):
    """WM_CLOSE to the game's window on the hidden desktop: what Alt+F4 or the X sends."""
    exe = os.path.join(coop.win64(coop.install_for(role)), "Darkest.exe").lower()
    pid = next(p for p, path in coop.running() if path.lower() == exe)
    u, sent = ctypes.windll.user32, []
    u.OpenDesktopW.restype = ctypes.c_void_p
    desk = ctypes.c_void_p(u.OpenDesktopW(coop.HIDDEN_DESKTOP, 0, False, 0x01FF))
    kind = ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)

    def each(hwnd, _):
        owner = ctypes.c_ulong()
        u.GetWindowThreadProcessId(ctypes.c_void_p(hwnd), ctypes.byref(owner))
        if owner.value == pid and u.IsWindowVisible(ctypes.c_void_p(hwnd)):
            sent.append(hwnd)
        return True
    u.EnumDesktopWindows(desk, kind(each), None)

    def post():
        u.SetThreadDesktop(desk)
        for hwnd in sent:
            u.PostMessageW(ctypes.c_void_p(hwnd), 0x0010, None, None)
    th = t.threading.Thread(target=post)
    th.start()
    th.join()
    end = time.time() + 40
    while time.time() < end and any(p == pid for p, _ in coop.running()):
        time.sleep(1)
    return not any(p == pid for p, _ in coop.running())


def hostquit():
    t.expect(close_window("host"), "the host's game closed by itself")
    coop.kill_all("host")
    coop.kill_all("guest")
    coop.kill_all("guest2")
    want = host_again()
    back("guest2", 3)
    back("guest", 2)
    after_host(want)


def full():
    coop.kill_all("host")
    p = coop.kept_players()
    for n in range(4, 9):
        p["place%d" % n] = ("%02x" % n) * 16
        p["name%d" % n] = "Friend %d" % n
    coop.kept_players(**p)
    host_again()
    coop.launch("guest3", SLOT["guest3"], flags_override=FLAGS)
    t.expect(t.wait("guest3", r"NO FREE PLACE", 120), "somebody new is refused, and told why")
    t.expect(t.wait("host", r"every place is kept", 5), "the host's log says so")
    t.do("host", "click 23 21", "sleep 700", "click 30 123", "sleep 900")
    subprocess.call([t.PY, os.path.join(t.HERE, "coop.py"), "shot"])
    if FREE:
        t.do("host", "click " + FREE, "sleep 900")
        t.expect(t.wait("host", r"the host freed Player \d's place", 5), "the host frees a place in the panel")
        n = int(re.findall(r"the host freed Player (\d)'s place", t.log("host"))[-1])
        coop.kill_all("guest3")
        back("guest3", n)
        t.expect(t.wait("guest", IS % 2, 1) and not re.search(r"Player [23] lost", t.log("host")), "nobody else moved")


FREE = "76 588"             # Player 6's "Free this place", with these players and the panel at its first place
if __name__ == "__main__":
    try:
        start()
        for case in sys.argv[1:] or ["swapped", "dead", "new", "hostkill", "hostquit", "full"]:
            print(case, flush=True)
            {"swapped": swapped, "dead": dead, "new": new, "hostkill": hostkill,
             "hostquit": hostquit, "full": full}[case]()
        for r in ("guest", "guest2"):
            t.expect(not re.search(r"DESYNC @|STALL:|raised an exception", t.log(r)), "%s: nothing went wrong" % r)
        d = os.path.join(os.path.dirname(t.HERE), "research", "return_test")
        os.makedirs(d, exist_ok=True)
        for r in ("host", "guest", "guest2", "guest3"):
            open(os.path.join(d, r + ".log"), "w", encoding="utf-8").write(t.log(r))
    finally:
        subprocess.call([t.PY, os.path.join(t.HERE, "coop.py"), "kill"], stdout=subprocess.DEVNULL)
    print("FAIL" if t.bad else "PASS")
    sys.exit(bool(t.bad))
