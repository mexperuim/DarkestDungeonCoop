"""Print the engine's own log lines for one turn: from the Nth 'bs_turn_do_skill'
state change to the next 'bs_after_turn_damage_heal', for host and guest app.log,
side by side as lists (timestamps stripped)."""
import re, sys
import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rig  # noqa: E402  (where the game installs are)

N = int(sys.argv[1]) if len(sys.argv) > 1 else 14
LOGS = {"host": os.path.join(rig.COMMON, r"DarkestDungeon2\app.log"),
        "guest": os.path.join(rig.COMMON, r"DarkestDungeon\app.log")}

def window(path, n):
    lines = [l.rstrip() for l in open(path, encoding="utf-8", errors="replace") if l.strip()]
    starts = [i for i, l in enumerate(lines) if "state change to bs_turn_do_skill," in l]
    # Fights restart the count; use the LAST fight's Nth do_skill.
    fight = [i for i, l in enumerate(lines) if "state change to bs_after_create" in l]
    first = fight[-1] if fight else 0
    starts = [i for i in starts if i > first]
    if len(starts) < n:
        return ["only %d do_skill states" % len(starts)]
    a = starts[n - 1]
    b = next((i for i in range(a, len(lines)) if "bs_after_turn_damage_heal" in lines[i]), len(lines))
    out = []
    for l in lines[a:b + 1]:
        l = re.sub(r"^\[[^\]]*\] ", "", l)
        l = re.sub(r"PID: \d+ ", "", l)
        l = re.sub(r"\. \d+$", "", l)
        out.append(l)
    return out

h = window(LOGS["host"], N)
g = window(LOGS["guest"], N)
print("host %d lines, guest %d lines" % (len(h), len(g)))
for i in range(max(len(h), len(g))):
    a = h[i] if i < len(h) else ""
    b = g[i] if i < len(g) else ""
    mark = "  " if a == b else "!!"
    if a == b:
        print("%s %s" % (mark, a[:150]))
    else:
        print("%s H %s\n%s G %s" % (mark, a[:150], mark, b[:150]))
