"""Line up the DRAW Battle lines of host and guest inside the last fight and show
every draw one side made that the other did not (by value), with call sites.
Also tallies call sites per side, so a site only one machine ever calls stands out."""
import re, collections
import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rig  # noqa: E402  (where the game installs are)

H = os.path.join(rig.COMMON, r"DarkestDungeon2\_windows\win64\ddcoop-host.log")
G = os.path.join(rig.COMMON, r"DarkestDungeon\_windows\win64\ddcoop-guest.log")
DRAW = re.compile(r"^\[([\d:.]+)\] DRAW Battle ([\d.]+)  from(.*)$")

def fight_draws(path):
    lines = open(path, encoding="utf-8", errors="replace").read().splitlines()
    start = max(i for i, l in enumerate(lines) if "BATTLE SEED" in l or "reseed" in l and "Battle" in l)
    out = []
    for l in lines[start:]:
        m = DRAW.match(l)
        if m:
            out.append((m.group(1), m.group(2), m.group(3).strip()))
        if "battle over" in l:
            break
    return out

h, g = fight_draws(H), fight_draws(G)
print("in-fight draws: host %d, guest %d" % (len(h), len(g)))
sites_h = collections.Counter(x[2] for x in h)
sites_g = collections.Counter(x[2] for x in g)
print("\ncall sites (host count / guest count):")
for s in sorted(set(sites_h) | set(sites_g), key=lambda s: -(sites_h[s] + sites_g[s])):
    flag = "" if sites_h[s] == sites_g[s] else "   <-- differs"
    print("  %4d / %-4d %s%s" % (sites_h[s], sites_g[s], s, flag))

# Values drawn by one side only (the streams are re-aligned at each decision, so
# compare as multisets).
vh = collections.Counter(x[1] for x in h)
vg = collections.Counter(x[1] for x in g)
only_g = [x for x in g if vg[x[1]] > vh[x[1]]]
only_h = [x for x in h if vh[x[1]] > vg[x[1]]]
print("\nvalues only the guest drew: %d" % len(only_g))
for x in only_g[:15]: print("  G", x)
print("values only the host drew: %d" % len(only_h))
for x in only_h[:15]: print("  H", x)
