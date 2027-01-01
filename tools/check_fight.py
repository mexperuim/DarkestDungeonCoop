"""Verdict for one automated fight: reads both logs, prints a few lines.

    python tools\\check_fight.py [HOSTLOG GUESTLOG] [--unfinished]

--unfinished: the test stopped in the middle of the fight; what was played must still agree.

FAIL names the problem and the time to look at; there is no need to read the
logs themselves unless it does.
"""
import os
import re
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rig  # noqa: E402  (where the game installs are)

ROOT = rig.COMMON
HOST = os.path.join(ROOT, r"DarkestDungeon2\_windows\win64\ddcoop-host.log")
GUEST = os.path.join(ROOT, r"DarkestDungeon\_windows\win64\ddcoop-guest.log")
UNFINISHED = "--unfinished" in sys.argv
ARGS = [a for a in sys.argv[1:] if not a.startswith("--")]
if len(ARGS) == 2:
    HOST, GUEST = ARGS

TS = re.compile(r"^\[(\d\d:\d\d:\d\d)\.\d+\] (.*)$")
DECISION = re.compile(r"DECISION #(\d+) \[(\w+)\].*?(\w[\w ']*) \((?:monster|hero|HERO)\) uses "
                      r"skill id=(-?\d+)")
MOVE = re.compile(r"MOVE #(\d+)\s+(\S+).*shifts (-?\d+)")


def load(path):
    out = []
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            for line in f:
                m = TS.match(line.rstrip("\n"))
                if m:
                    out.append((m.group(1), m.group(2)))
    except OSError:
        pass
    return out


def decisions(log):
    out = []
    for _, s in log:
        m = DECISION.search(s)
        if m:
            out.append((int(m.group(1)), m.group(2), m.group(3).strip(), m.group(4)))
    return out


host, guest = load(HOST), load(GUEST)
fails, notes = [], []

if not host or not guest:
    print("FAIL  no logs (%s / %s)" % (os.path.basename(HOST), os.path.basename(GUEST)))
    sys.exit(1)

# --- both sides in the same fight -------------------------------------------
hd, gd = decisions(host), decisions(guest)
notes.append("decisions: host %d, guest %d" % (len(hd), len(gd)))
if not hd or not gd:
    fails.append("one side executed no decisions at all (host %d, guest %d)" % (len(hd), len(gd)))

# BY NUMBER, not by position: a guest that reloads mid-fight never plays the
# decisions its save already holds, so its log has gaps the host's has not.
hmap = {d[0]: d[1:] for d in hd}
gmap = {d[0]: d[1:] for d in gd}
for n in sorted(set(hmap) & set(gmap)):
    if hmap[n] != gmap[n]:
        fails.append("decision %d differs: host %s, guest %s" % (n, hmap[n], gmap[n]))
        break
skipped = sorted(set(hmap) - set(gmap))
if skipped and len(skipped) < len(hmap):
    notes.append("decisions the guest did not play itself (in a save it loaded): %s"
                 % ", ".join("#%d" % n for n in skipped))
extra = sorted(set(gmap) - set(hmap))
if UNFINISHED and extra == [max(gmap, default=0)]:
    extra = []                                  # stopped between the two games' lines
if extra:
    fails.append("the guest played decision(s) the host never did: %s"
                 % ", ".join("#%d" % n for n in extra))

# --- stalls, timeouts, desyncs ----------------------------------------------
for name, log in (("host", host), ("guest", guest)):
    for t, s in log:
        if s.startswith("STALL:"):
            fails.append("%s STALL at %s: %s" % (name, t, s[7:120]))
            break
    for t, s in log:
        if "gate: TIMEOUT" in s:
            fails.append("%s turn-gate timeout at %s" % (name, t))
            break
    for t, s in log:
        m = re.search(r"snapshots checked (\d+) with (\d+) disagreement", s)
        if m and int(m.group(2)) > 0:
            fails.append("%s reported %s disagreement(s) at %s" % (name, m.group(2), t))
            break
    for t, s in log:
        if "REFUSING" in s or "NOT SUPPORTED" in s or "VERSION MISMATCH" in s:
            fails.append("%s refused something at %s: %s" % (name, t, s[:110]))
            break

# --- repaired while it was fought -------------------------------------------
# A guest that loads the host's save in the middle of a fight carries on as if nothing had
# happened, but the two fights had come apart. Joining before the fight is no repair.
fighting = False
for t, s in guest:
    if "battle IGNITED" in s:
        fighting = True
    elif fighting and s.startswith("rejoin requested"):
        fails.append("the guest had to load the host's save during the fight, at %s (%s)" % (t, s[18:80]))
        break
    elif s.startswith("battle over"):
        fighting = False

# --- a load that never finished ---------------------------------------------
for name, log in (("host", host), ("guest", guest)):
    stuck = [(t, s) for t, s in log if "still in state" in s]
    if stuck and not [1 for _, s in log if s.startswith("battle over")]:
        t, s = stuck[-1]
        m = re.search(r"still in state (\d+) \((\w+)\) after (\d+)s", s)
        if m:
            fails.append("%s never finished loading: %s for %ss (last report %s)"
                         % (name, m.group(2), m.group(3), t))

# --- did the fight finish on both sides? ------------------------------------
over = {n: [t for t, s in log if s.startswith("battle over")]
        for n, log in (("host", host), ("guest", guest))}
notes.append("fights finished: host %d, guest %d" % (len(over["host"]), len(over["guest"])))
if not UNFINISHED and (not over["host"] or not over["guest"]):
    fails.append("the fight did not end on both sides (host %d, guest %d)"
                 % (len(over["host"]), len(over["guest"])))

moves = sum(1 for _, s in host + guest if MOVE.search(s))
notes.append("moves/passes seen: %d" % moves)

for n in notes:
    print("      " + n)
if fails:
    for f in fails:
        print("FAIL  " + f)
    sys.exit(1)
print("PASS  the fight played out the same on both sides")
