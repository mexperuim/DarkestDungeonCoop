"""A guest cannot leave the dungeon before the host, and is never trapped in it.

    python tools\\leave_test.py            all three
    python tools\\leave_test.py host       refused while the host is inside; comes home with the host
    python tools\\leave_test.py gone       the host's game is gone: the guest may leave
    python tools\\leave_test.py button     the guest presses Disconnect in the panel: it may leave
"""
import os
import re
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import camp_test as t  # noqa: E402
import coop  # noqa: E402

DISCONNECT = ("23 21", "30 194", "95 372")   # the panel, its Connection part, the button (1280x720)


def state(role):
    return int(re.findall(r"game state \d+ \(0x\w+\) -> (\d+)", t.log(role))[-1])


def start():
    r = subprocess.run([t.PY, os.path.join(t.HERE, "coop.py"), "session", "--no-shot", "--setup", "crate"], capture_output=True, text=True)
    if "session ready" not in r.stdout:
        raise SystemExit("no session:\n" + r.stdout[-400:])
    t.do("guest", "leave")               # the leave question answered yes
    t.expect(t.wait("guest", r"leaving the dungeon is the host's decision", 20), "refused while the host is in the dungeon")
    t.expect(t.wait("guest", r'say: "The host takes us home', 5), "a hero says why")
    time.sleep(3)
    t.expect(state("guest") == 8 and state("host") == 8, "both still in the dungeon")


def host():
    t.do("host", "leave", "next")
    t.expect(t.wait("host", r"-> 19 \(0x13\)", 60), "the host goes home")
    t.expect(t.wait("guest", r"-> 19 \(0x13\)", 90), "the guest comes home with it")


def leaves():
    t.do("guest", "leave", "next")
    t.expect(t.wait("guest", r"-> 9 \(0x9\)", 30), "now the guest leaves the dungeon")
    t.expect(t.wait("guest", r"-> 19 \(0x13\)", 60), "and reaches the Hamlet")


def gone():
    coop.kill_all("host")
    t.expect(t.wait("guest", r"net: .*(lost|gone|disconnected)", 40), "the guest's game says the host is gone")
    leaves()


def button():
    t.do("guest", *[s for spot in DISCONNECT for s in ("click " + spot, "sleep 900")])
    t.expect(t.wait("host", r"Player 2 (lost|left|has left|disconnected)", 20), "the host sees it leave")
    leaves()


if __name__ == "__main__":
    for case in sys.argv[1:] or ["host", "gone", "button"]:
        print(case, flush=True)
        try:
            start()
            {"host": host, "gone": gone, "button": button}[case]()
        finally:
            subprocess.call([t.PY, os.path.join(t.HERE, "coop.py"), "kill"], stdout=subprocess.DEVNULL)
    print("FAIL" if t.bad else "PASS")
    sys.exit(bool(t.bad))
