"""Did the games part anywhere in a run, even for a moment, even if the mod mended it?

    python tools\\desync_scan.py <folder with the logs of one session> ...

The user's rule (2026-12-31): every triggered desync check is investigated, whatever the test itself
says. TRIGGERS are lines that say a game was not where the host's was. ROUTINE lines are the host's
values being handed over at a point where the games do not share them yet, by design; they are counted,
so a jump in them is seen. compare() looks at the games themselves and needs no line from the mod.
"""
import collections
import glob
import os
import re
import sys

TRIGGERS = [(k, re.compile(p)) for k, p in [
    ("fights differ", r"DESYNC @\d+: \d+ actor|snapshots checked \d+ with [1-9]"),
    ("fight value corrected", r"DESYNC @\d+: (corrected|guid=)"),
    ("stall", r"^STALL:|turn-gate|gate: TIMEOUT"),
    ("turn order differs", r"the two fights disagree|MONSTER CONTROL: .* still has an answer queued"),
    ("initiative dice differ", r"initiative: this machine's dice had drifted"),
    ("turn dice differ", r"turn dice: this machine's dice had drifted before turn (?!0's start \(decision 0\) -- rolling bleed, blight and Death's Door from the host's$)"),
    ("dice not coming", r"(turn dice|initiative): .*(not coming|rolling on this machine's own)"),
    ("old fight loaded", r"loaded fight: this is the fight as it was"),
    ("affliction dice differ", r"resolve check: .*(drifted|had already parted)"),
    ("surprise too late", r"surprise: .*(this fight may disagree|could not write)"),
    ("move corrected", r"MOVE corrected"),
    ("other monsters", r"began with other monsters"),
    ("monster list differs", r"slot\(s\) still disagree"),
    ("fight never came", r"never brought into this fight|tile fight: .*(stalled at state|can never start|maps disagree|REFUSING)"),
    ("party order differs", r"party order: "),
    ("affliction needs a reload", r"became (afflicted|virtuous) .*(needs the host's save|will load the host's save|could not follow)"),
    ("camp differs", r"camp check disagreed"),
    ("pack differs", r"inventory has drifted|supplies: could not add"),
    ("mods not loaded", r"^mods: (NOT LOADED here|.* was loaded without a list)"),
    ("wave differs", r"^wave: .*came out differently"),
    ("Hamlet differs", r"this Hamlet differs|embark party .* is not the host's \("),
    ("left out of step", r"FAULTED|out of step|START-UP STOPPED|MOD MISMATCH"),
]]
ROUTINE = [(k, re.compile(p)) for k, p in [
    ("first turn's second dice", r"turn dice: (this machine's dice had drifted before turn 0's start \(decision 0\)|first shared)"),
    ("surprise from the host", r"surprise: the host's battle has .* using the host's"),
    ("heroes outside fights", r"^party: hero guid=\d+ (HP|stress) "),
    ("torch, supplies, position", r"^(movement: (torchlight|party position)|supplies: .* to match|tile fight: torchlight)"),
    ("monster's ready skills", r"^brain cooldowns: .* on the game that commands it"),
    ("hero order in a hallway", r"^hallway: moved hero"),
    ("the owner's choice used dice", r"^\s*RNG realigned for"),
    ("curio and trap effects", r"^effect sync: queued"),
]]
LINE = re.compile(r"^\[(\d\d:\d\d:\d\d\.\d+)\] (.*)")


def lines(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        for n, x in enumerate(f, 1):
            m = LINE.match(x.rstrip())
            if m:
                yield n, m.group(1), m.group(2)


def scan(path):
    """([(kind, time, line number, text)], Counter of routine lines)"""
    found, routine, fighting = [], collections.Counter(), False
    for n, at, text in lines(path):
        if "battle IGNITED" in text:
            fighting = True
        elif text.startswith("battle over"):
            fighting = False
        elif fighting and text.startswith("rejoin requested"):
            found.append(("save loaded in mid-fight", at, n, text))
        for kind, p in TRIGGERS:
            if p.search(text):
                found.append((kind, at, n, text))
                break
        else:
            for kind, p in ROUTINE:
                if p.search(text):
                    routine[kind] += 1
                    break
    return found, routine


def facts(path):
    """What the games must agree on: {(what, fight, which): [(value, time)]}, and the number of fights. Decisions
    are counted on through all fights, also by a game that loaded one, so they need no fight number."""
    out, fight, last = {}, 0, None

    def add(what, f, which, value, at):
        out.setdefault((what, f, which), []).append((value, at))

    for _, at, text in lines(path):
        if "battle IGNITED" in text:
            fight, last = fight + 1, None
        m = re.match(r"DECISION #(\d+) .*?rng=(-?\d+)", text)
        if m:
            last = m.group(1)
            add("dice at decision", 0, last, m.group(2), at)
            continue
        m = re.match(r"state -> bs_after_turn_damage_heal .*rng=(-?\d+)", text)
        if m and last:
            add("dice after decision", 0, last, m.group(1), at)
            last = None
        m = re.match(r"units: action (\d+), turn of (\d+):(.*)", text)
        if m:
            add("units", 0, "at the turn of %s after decision %s" % (m.group(2), m.group(1)), m.group(3).strip(), at)
        m = re.match(r"mods: this game loaded the campaign with (\d+ of its \d+ mod\(s\), \d+ file)", text)
        if m:
            out[("loaded mods", 0, "of the campaign")] = [(m.group(1), at)]      # the last load counts
        m = re.match(r"STATS guid=(\d+) (.*)", text)
        if m and int(m.group(1)) < 100:         # heroes: the same number on every game
            v = re.search(r"\bAB8=(\S+)", m.group(2))
            if v:
                add("walking speed (a mod's value) of hero", fight, m.group(1), v.group(1), at)
    return out, fight


def entered(path):
    """[(time, area, tiles)] as the party walks into each area, and as the host tells the guests: what it cleared
    since it walked in is in the save a returning guest loads."""
    out = []
    for _, at, text in lines(path):
        m = re.match(r"map tiles \(\w+, (?:entered|sent)\) (\w+): (.*)", text)
        if m:
            out.append((at, m.group(1), m.group(2)))
    return out


def compare_tiles(host, guest):
    """A guest enters an area just after the host: its tiles against the host's latest entry there."""
    h, bad = entered(host), []
    for at, area, tiles in entered(guest):
        before = [x for x in h if x[1] == area and x[0] <= at]
        if before and before[-1][2] != tiles:
            bad.append((at, area, tiles, before[-1][2]))
    if not bad:
        return []
    at, area, tiles, want = bad[0]
    return [("hallway holds other things", at, 0, "%s: host %s, here %s (%d time(s))" % (area, want, tiles, len(bad)))]


def units_part(host, here):
    """The first unit that differs, instead of two lines full of numbers."""
    a, b = host.split(), here.split()
    for x, y in zip(a, b):
        if x != y:
            return "host %s, here %s" % (x, y)
    return "host has %d unit(s), here %d" % (len(a), len(b))


def compare(host, guest):
    """Differences between two logs of the same session, the first of each kind."""
    (h, hn), (g, gn) = facts(host), facts(guest)
    seen, out = collections.OrderedDict(), []
    for k in h:
        if k not in g or (k[1] and hn != gn):       # one of them was away for a fight: those numbers do not line up
            continue
        want = [v for v, _ in h[k]]
        wrong = [x for x in g[k] if x[0] not in want]
        if wrong:
            seen.setdefault(k[0], []).append((k, want[0], wrong[0]))
    for kind, bad in seen.items():
        k, want, (value, at) = bad[0]
        what = units_part(want, value) if kind == "units" else "host %s, here %s" % (want, value)
        out.append((kind + " differs", at, 0, "%s %s: %s (%d time(s))" % (kind, k[2], what, len(bad))))
    return out


TAKEN = re.compile(r"turn dice: the loaded fight's dice now stand where the host's stood")


def compare_taken_over(host, guest):
    """A turn whose start was taken over from the host after a load in mid-fight is in order only if it is the
    first in that fight since this game was last told to load, and the very next look at every unit is the same
    on both games. (A player can load one fight several times: 2027-01-01, late_loading, four times.)"""
    fights = [at for _, at, text in lines(host) if "battle IGNITED" in text]
    loads = 0
    h, _ = facts(host)
    out, before, waiting = [], None, None
    for n, at, text in lines(guest):
        loads += text.startswith("rejoin requested:")
        if TAKEN.search(text):
            if waiting:
                out.append(("turn taken over without proof", waiting[0], waiting[1], "nothing to compare after it"))
            fight = (sum(x <= at for x in fights), loads)
            if fight == before:
                out.append(("turn taken over twice", at, n, text))
            before, waiting = fight, (at, n)
        m = re.match(r"units: action (\d+), turn of (\d+):(.*)", text) if waiting else None
        if m:
            key = ("units", 0, "at the turn of %s after decision %s" % (m.group(2), m.group(1)))
            want = [v for v, _ in h.get(key, [])]
            if not want:
                out.append(("turn taken over without proof", at, n, "the host has no such turn: " + key[2]))
            elif m.group(3).strip() not in want:
                out.append(("loaded fight differs", at, n, units_part(want[0], m.group(3).strip())))
            waiting = None
    if waiting:
        out.append(("turn taken over without proof", waiting[0], waiting[1], "nothing to compare after it"))
    return out


def session(folder):
    """Everything about one session's logs: [(game, kind, time, line, text)], Counter"""
    logs = [p for p in sorted(glob.glob(os.path.join(folder, "*.log"))) if "shared" not in os.path.basename(p) and "app" not in os.path.basename(p)]
    found, routine = [], collections.Counter()
    for p in logs:
        f, r = scan(p)
        found += [(os.path.basename(p)[:-4],) + x for x in f]
        routine += r
    host = [p for p in logs if os.path.basename(p).startswith("host")]
    if len(host) == 1:
        for p in logs:
            if p != host[0]:
                found += [(os.path.basename(p)[:-4],) + x for x in compare(host[0], p) + compare_tiles(host[0], p) + compare_taken_over(host[0], p)]
    return found, routine


def summary(found):
    """One entry per kind: {kind: (how many, the first)}"""
    out = collections.OrderedDict()
    for x in found:
        n, first = out.get(x[1], (0, x))
        out[x[1]] = (n + 1, first)
    return out


if __name__ == "__main__":
    bad = 0
    for a in sys.argv[1:]:
        for d in sorted(glob.glob(a)):
            if not os.path.isdir(d):
                continue
            f, r = session(d)
            bad += bool(f)
            print("%s: %s%s" % (os.path.basename(d.rstrip("/\\")), "DESYNC" if f else "none", "" if not r else "   (routine: %s)" % ", ".join("%s %d" % x for x in r.items())))
            for kind, (n, x) in summary(f).items():
                print("    %-28s %3dx  first: %s %s line %d: %s" % (kind, n, x[0], x[2], x[3], x[4][:150]))
    sys.exit(bool(bad))
