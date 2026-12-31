"""Players who come back keep their number, and with it their team and heroes.

    python tools\\return_test.py            all three, in one session (host, two guests on H and M)
    python tools\\return_test.py swapped    both guests restart, the second one is back first
    python tools\\return_test.py dead       a guest is back before the host noticed its old link was dead
    python tools\\return_test.py new        somebody new joins while Player 2 is away, then Player 2 returns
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


def new():
    coop.kill_all("guest")
    back("guest3", 4)
    back("guest", 2)


if __name__ == "__main__":
    try:
        start()
        for case in sys.argv[1:] or ["swapped", "dead", "new"]:
            print(case, flush=True)
            {"swapped": swapped, "dead": dead, "new": new}[case]()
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
