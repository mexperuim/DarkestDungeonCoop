"""Regression check for one co-op session: reads both logs, prints PASS/FAIL.

Every line here is a behaviour that has worked at some point. Run it after any
test session; a FAIL names the time to look at instead of reading 5 MB of log.

    python check_run.py            # dev layout (guest log in DarkestDungeon2)
    python check_run.py HOST GUEST # explicit paths
"""
import os
import re
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rig  # noqa: E402  (where the game installs are)

ROOT = rig.COMMON
HOST = os.path.join(ROOT, r"DarkestDungeon\_windows\win64\ddcoop-host.log")
GUEST = os.path.join(ROOT, r"DarkestDungeon2\_windows\win64\ddcoop-guest.log")
if not os.path.exists(GUEST):   # single-install layout
    GUEST = os.path.join(ROOT, r"DarkestDungeon\_windows\win64\ddcoop-guest.log")
# A game started with no role (the Host / Join buttons decide later) keeps
# writing plain ddcoop.log, so fall back to that in each install.
if not os.path.exists(HOST):
    HOST = os.path.join(ROOT, r"DarkestDungeon\_windows\win64\ddcoop.log")
if not os.path.exists(GUEST):
    GUEST = os.path.join(ROOT, r"DarkestDungeon2\_windows\win64\ddcoop.log")
if len(sys.argv) == 3:
    HOST, GUEST = sys.argv[1], sys.argv[2]

TS = re.compile(r"^\[(\d\d:\d\d:\d\d)\.\d+\] (.*)$")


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


host, guest = load(HOST), load(GUEST)
results = []


def report(status, name, detail=""):
    results.append((status, name, detail))


def find(log, pat):
    rx = re.compile(pat)
    return [(t, s) for t, s in log if rx.search(s)]


if not host or not guest:
    print("missing log(s):", HOST if not host else "", GUEST if not guest else "")
    sys.exit(1)

# --- join -------------------------------------------------------------------
joins = find(guest, r"JOIN: SUCCEEDED")
report("PASS" if joins else "FAIL", "guest joined the host's campaign",
       f"{len(joins)} join(s)" if joins else "no JOIN: SUCCEEDED")

# --- re-syncs ----------------------------------------------------------------
syncs = find(host, r"resync #\d+:")
bad = find(host, r"resync: copying .* (was incomplete|failed)")
report("PASS" if syncs and not bad else ("FAIL" if bad else "INFO"),
       "re-sync copies complete",
       f"{len(syncs)} copied, {len(bad)} incomplete")

# --- each rejoin lands where the host is ---------------------------------------
# After "host returned to town" the guest's next join must NOT land in a raid.
town_syncs = [t for t, s in find(guest, r"host says re-sync \(host returned to town\)")]
for t in town_syncs:
    after = [(jt, js) for jt, js in joins if jt >= t]
    if not after:
        report("FAIL", "guest rejoined after the Hamlet re-sync", f"{t}: never rejoined")
        continue
    jt, js = after[0]
    st = re.search(r"state (\d+)", js)
    state = int(st.group(1)) if st else -1
    report("FAIL" if state in (6, 7, 8, 25) else "PASS",
           "Hamlet re-sync lands the guest in town",
           f"{t} -> joined at {jt} in state {state}")

# --- crashes -------------------------------------------------------------------
lost = find(host, r"net: peer lost")
report("FAIL" if lost else "PASS", "guest stayed alive",
       ", ".join(t for t, _ in lost) if lost else "")
guest_ex = [x for x in find(guest, r"!!! EXCEPTION") if "KERNEL32" not in x[1]]
host_lost_guest_end = guest[-1][0] if guest else "?"
report("INFO", "guest log ends at", host_lost_guest_end)

# --- battles -------------------------------------------------------------------
dis = find(host, r"snapshots checked \d+ with ([1-9]\d*) disagreement")
dis += find(guest, r"snapshots checked \d+ with ([1-9]\d*) disagreement")
report("FAIL" if dis else "PASS", "battle snapshots agree",
       f"{len(dis)} fight(s) with disagreements" if dis else "")
# Disagreements in a fight that has not ended yet never reach a "battle over"
# summary, so count the guest's live DESYNC lines too.
live = [x for x in find(guest, r"DESYNC @\d+: guid=") if "NOT on the host" not in x[1]]
fixed = find(guest, r"DESYNC @\d+: (corrected|guid=\d+ is dead on the host)")
report("WARN" if live else "PASS", "no per-actor disagreements (incl. running fight)",
       f"{len(live)} seen, {len(fixed)} corrected" if live else "")
refused = find(guest, r"guid map: slot .* refusing")
report("WARN" if refused else "PASS", "guid map pairs every actor",
       f"{len(refused)} refusal(s)" if refused else "")
unmatched = find(guest, r"unmatched") + find(host, r"unmatched")
report("WARN" if unmatched else "PASS", "no unmatched actions", f"{len(unmatched)}")

# --- movement ------------------------------------------------------------------
moves_h = find(host, r"movement: host is in")
moves_g = find(guest, r"movement: following the host")
refuse = find(guest, r"movement: REFUSING")
report("FAIL" if refuse else ("PASS" if moves_g else "INFO"), "guest follows room to room",
       f"host {len(moves_h)} moves, guest followed {len(moves_g)}, refused {len(refuse)}")
pos = find(guest, r"movement: party position")
report("INFO", "corridor position updates applied", str(len(pos)))

# --- which fights reached the guest -------------------------------------------
def ignitions(log):
    out = []
    for t, s in find(log, r'AREA DUMP \(\w+\) "(\w+)" battle IGNITED'):
        out.append((t, re.search(r'"(\w+)"', s).group(1)))
    return out

# The guest's own "IGNITED" dump is NOT evidence: its battle-live flag follows
# the host, so it fires even when the guest's party is standing idle. Only the
# guest's own battle state machine reaching bs_turn_start counts.
def secs(t):
    h, m, s = (int(x) for x in t.split(":"))
    return h * 3600 + m * 60 + s

guest_turns = [secs(t) for t, _ in find(guest, r"state -> bs_turn_start")]
# A fight resumed from the save ignites while the host is still loading the
# dungeon (state=6); the guest reaches it only once its own load finishes, which
# took 47 s in one run. Those get as long as a load takes.
loading = {t for t, s in find(host, r'battle IGNITED here .* state=6')}
for t, n in ignitions(host):
    limit = 120 if t in loading else 40
    got = any(0 <= g - secs(t) <= limit for g in guest_turns)
    report("PASS" if got else "FAIL", f"fight in {n} reached the guest", t)

# --- mods ------------------------------------------------------------------------
mm = find(guest, r"MOD MISMATCH|missing \d+ mod")
report("WARN" if mm else "PASS", "mods match", mm[-1][1][:80] if mm else "")

# --- print -------------------------------------------------------------------------
w = max(len(n) for _, n, _ in results)
for status, name, detail in results:
    print(f"{status:4}  {name:<{w}}  {detail}")
fails = sum(1 for r in results if r[0] == "FAIL")
print(f"\n{fails} FAIL, {sum(1 for r in results if r[0] == 'WARN')} WARN")
