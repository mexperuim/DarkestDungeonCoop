"""A guest cannot leave the dungeon before the host; after the host it can, and comes home.

    python tools\\leave_test.py
"""
import os
import re
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import camp_test as t  # noqa: E402


def state(role):
    return int(re.findall(r"game state \d+ \(0x\w+\) -> (\d+)", t.log(role))[-1])


r = subprocess.run([t.PY, os.path.join(t.HERE, "coop.py"), "session", "--no-shot", "--setup", "crate"], capture_output=True, text=True)
if "session ready" not in r.stdout:
    raise SystemExit("no session:\n" + r.stdout[-400:])
try:
    t.do("guest", "leave")               # the leave question answered yes
    t.expect(t.wait("guest", r"leaving the dungeon is the host's decision", 20), "refused while the host is in the dungeon")
    time.sleep(3)
    t.expect(state("guest") == 8 and state("host") == 8, "both still in the dungeon")
    t.do("host", "leave", "next")
    t.expect(t.wait("host", r"-> 19 \(0x13\)", 60), "the host goes home")
    t.expect(t.wait("guest", r"-> 19 \(0x13\)", 90), "the guest comes home with it")
finally:
    subprocess.call([t.PY, os.path.join(t.HERE, "coop.py"), "kill"], stdout=subprocess.DEVNULL)
print("FAIL" if t.bad else "PASS")
sys.exit(bool(t.bad))
