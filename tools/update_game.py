"""Darkest Dungeon was updated: carry the mod over to the new game version.

    python tools\\update_game.py                 look only: what moved, what needs a person
    python tools\\update_game.py --apply         ...and write it to DDCoop\\src\\dd_offsets.h, build, run the quick tests
    python tools\\update_game.py --accept        after the tests passed: the released mod runs on this game version

It needs the previous Darkest.exe (research\\build_<id>\\, kept by this command) and the new one (the
Steam install's, or --new <exe>). It stops at the first step that needs a person, and says at what.

NEVER A GUESS. An address is taken over only if the function it is in, or every instruction that
refers to it, is the same in both versions. A field position is taken over only on evidence: it is
unchanged unless changed functions show it moved; it moved if they say so clearly, or if they say
so and its neighbours on both sides moved by the same amount. Everything else is a question.
THE VERSION LOCK STAYS. The released mod keeps itself off on the new version until --accept, which
refuses unless this command's own tests passed on exactly this source.
"""
import argparse
import collections
import concurrent.futures
import glob
import hashlib
import json
import os
import re
import shutil
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SRC = os.path.join(ROOT, "DDCoop", "src")
OFFSETS = os.path.join(SRC, "dd_offsets.h")
VERSIONS = os.path.join(SRC, "game_version.cpp")
STATE = os.path.join(ROOT, "research", "update_game.json")
ADDRESS = 0x200000                       # from here on a value is an address, below it a position
QUICK = ["fight", "stress95", "item_outside", "inv_host", "embark"]
SAME_STRUCT = {"Hero": "Actor", "Defn": "Actor", "Display": "RaidDisplay", "Event": "RaidDisplay.event"}


def stop(why):
    print("\nSTOPPED: " + why)
    sys.exit(1)


def build_id(exe):
    b = open(exe, "rb").read(4096)
    pe = struct.unpack_from("<I", b, 0x3C)[0]
    return "%08X" % struct.unpack_from("<I", b, pe + 8)[0], struct.unpack_from("<I", b, pe + 80)[0]


def constants(paths):
    """name -> value of every hex constant in these files."""
    out = {}
    for p in paths:
        text = re.sub(r"//[^\n]*", "", open(p, encoding="utf-8", errors="replace").read())
        for m in re.finditer(r"constexpr\s+\w+\s+(k\w+\s*=[^;{]+);", text):
            for part in m[1].split(","):
                q = re.match(r"\s*(k\w+)\s*=\s*(0x[0-9A-Fa-f]+)\s*$", part, re.S)
                if q:
                    out[q[1]] = int(q[2], 0)
    return out


def tool(name, *args):
    r = subprocess.run([sys.executable, os.path.join(HERE, name)] + list(args), capture_output=True, text=True, errors="replace")
    if not os.path.exists(args[-1]):
        stop("%s gave no answer:\n%s" % (name, (r.stdout + r.stderr)[-800:]))


def port(old, new, work, names):
    """The two comparisons, at the same time. -> address map, position evidence."""
    amap, shift = os.path.join(work, "addresses.txt"), os.path.join(work, "positions.txt")
    want = os.path.join(work, "wanted.txt")
    open(want, "w").write("\n".join("%X" % v for v in sorted(set(names.values())) if v >= ADDRESS))
    for f in (amap, shift):
        if os.path.exists(f):
            os.remove(f)
    with concurrent.futures.ThreadPoolExecutor() as ex:
        a = ex.submit(tool, "port_bytes.py", old, new, "--only", want, "-o", amap)
        b = ex.submit(tool, "field_shift.py", old, new, "-o", shift)
        a.result()
        b.result()
    found = collections.defaultdict(set)
    for line in open(amap, encoding="utf-8"):
        t = line.split()
        if len(t) >= 3:
            found[int(t[0], 16)].add("?" if t[-1] == "LOOK" else t[1])
    seen, sizes = {}, {}
    for line in open(shift, encoding="utf-8"):
        m = re.match(r"(number|\s+)\s*([0-9A-F]+) -> (.*)", line)
        if m:
            votes = collections.Counter()
            for x in re.findall(r"=?(-?[0-9A-F]+) x(\d+)", m[3]):
                votes[int(x[0], 16)] += int(x[1])
            (sizes if m[1] == "number" else seen)[int(m[2], 16)] = votes
    return found, seen, sizes


def is_size(name):
    """How big one record is: a plain number in the code, not a position."""
    return bool(re.search(r"Stride|_Size|EntrySize", name))


def struct_of(name):
    s = name[1:].split("_")[0]
    return SAME_STRUCT.get(s, s)


def decide(names, found, seen, sizes):
    """name -> (new value or None, why)."""
    out = {}
    for n, v in names.items():
        if v < ADDRESS:
            continue
        got = found.get(v, set())
        out[n] = (int(next(iter(got)), 16), "same code") if len(got) == 1 and "?" not in got else \
            (None, "conflicting references: " + ", ".join(sorted(got)) if len(got) > 1 else "its function changed, has twins, or nothing refers to it")
    first = {}
    for n, v in names.items():
        if v >= ADDRESS:
            continue
        votes = (sizes if is_size(n) else seen).get(v)
        if not votes:
            first[n] = (v, "quiet")
            continue
        stay = votes.get(v, 0)
        moved = [(c, x) for x, c in votes.items() if x != v]
        top, to = max(moved) if moved else (0, v)
        if stay >= 5 * top:
            first[n] = (v, "stays")
        elif top >= 3 and top >= 5 * stay:
            first[n] = (to, "moved")
        else:
            first[n] = (None, to)
    groups = collections.defaultdict(list)
    for n in first:
        if names[n] >= 0x40 and not is_size(n):
            groups[struct_of(n)].append(n)
    for members in groups.values():
        members.sort(key=lambda n: names[n])
    for n, (new, why) in first.items():
        v = names[n]
        if is_size(n) and new is not None:
            out[n] = (new, "record size: " + ("no sign of a change" if new == v else "changed"))
            continue
        around = groups.get(struct_of(n), [])
        sure = [m for m in around if m != n and first[m][1] in ("moved", "stays")]
        below = [m for m in sure if names[m] <= v]
        above = [m for m in sure if names[m] >= v]
        lo = first[below[-1]][0] - names[below[-1]] if below else None
        hi = first[above[0]][0] - names[above[0]] if above else None
        if new is None:
            if lo is not None and lo == hi and lo != 0 and why == v + lo:
                out[n] = (why, "moved, like its neighbours")
            else:
                out[n] = (None, "unclear: changed functions say " + ", ".join(
                    "%X x%d" % (x, c) for x, c in (sizes if is_size(n) else seen)[v].most_common(4)))
        elif new == v and lo and lo == hi:
            out[n] = (None, "says it stayed, but its neighbours both moved by %+X" % lo)
        elif new == v and why == "quiet" and lo and hi is None:
            out[n] = (None, "nothing shows it, and the field before it moved by %+X" % lo)
        else:
            out[n] = (new, {"quiet": "no changed function uses it", "stays": "stays", "moved": "moved"}[why])
    return out


def write_offsets(names, answer):
    raw = open(OFFSETS, "rb").read().decode("utf-8")
    n = 0
    for name, (new, _) in answer.items():
        old = names[name]
        if new is None or new == old:
            continue
        rx = re.compile(r"(\b%s\s*=\s*)0x0*%X\b" % (name, old), re.I)
        raw, k = rx.subn(lambda m: "%s0x%X" % (m[1], new), raw)
        if k != 1:
            stop("%s was found %d times in dd_offsets.h" % (name, k))
        n += 1
    open(OFFSETS, "wb").write(raw.encode("utf-8"))
    print("dd_offsets.h: %d values changed" % n)


def source_print():
    h = hashlib.sha256()
    for f in sorted(glob.glob(os.path.join(SRC, "*"))):
        if os.path.basename(f) != "game_version.cpp":
            h.update(open(f, "rb").read())
    return h.hexdigest()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--apply", action="store_true")
    ap.add_argument("--accept", action="store_true")
    ap.add_argument("--old")
    ap.add_argument("--new")
    ap.add_argument("--names-from", help="read the old values from this source folder instead (for proving the command)")
    a = ap.parse_args()
    known = re.findall(r"\{0x([0-9A-F]{8})u, 0x([0-9A-F]+)u", open(VERSIONS, encoding="utf-8").read())
    if a.new:
        new = a.new
    else:
        import rig
        new = os.path.join(rig.GAME, "_windows", "win64", "Darkest.exe")
    new_id, new_size = build_id(new)
    old = a.old or os.path.join(ROOT, "research", "build_" + known[-1][0], "Darkest.exe")
    if not os.path.exists(old):
        stop("the previous game file is not at %s" % old)
    old_id = build_id(old)[0]
    print("game version %s -> %s" % (old_id, new_id))
    keep = os.path.join(ROOT, "research", "build_" + new_id)
    if not os.path.exists(os.path.join(keep, "Darkest.exe")):
        os.makedirs(keep, exist_ok=True)
        shutil.copy2(new, os.path.join(keep, "Darkest.exe"))
        print("kept a copy in research\\build_" + new_id)
    state = json.load(open(STATE)) if os.path.exists(STATE) else {}
    if a.accept:
        if state.get("passed") != [new_id, source_print()]:
            stop("the quick tests have not passed on this source and this game version (--apply runs them)")
        if new_id not in [k[0] for k in known]:
            s = open(VERSIONS, encoding="utf-8", newline="").read()
            last = re.findall(r"[ \t]*\{0x[0-9A-F]{8}u, 0x[0-9A-F]+u, \"[^\"]*\"\},\r?\n", s)[-1]
            s = s.replace(last, last + re.sub(r"0x[0-9A-F]{8}u, 0x[0-9A-F]+u", "0x%su, 0x%08Xu" % (new_id, new_size), last))
            open(VERSIONS, "w", encoding="utf-8", newline="").write(s)
        print("game version %s accepted. Older versions in kKnown no longer match these addresses: remove them." % new_id)
        return 0
    if new_id == old_id and not a.names_from:
        print("nothing to do: the mod already knows this version")
        return 0
    names = constants(glob.glob(os.path.join(a.names_from, "*.cpp")) + glob.glob(os.path.join(a.names_from, "*.h"))
                      if a.names_from else [OFFSETS])
    print("comparing the two versions for %d values (about 2 minutes) ..." % len(names), flush=True)
    answer = decide(names, *port(old, new, keep, names))
    ask = {n: w for n, (x, w) in answer.items() if x is None}
    kinds = collections.Counter("same" if x == names[n] else "changed" for n, (x, w) in answer.items() if x is not None)
    print("addresses and positions: %d changed, %d the same, %d need a person" % (kinds["changed"], kinds["same"], len(ask)))
    json.dump({n: [names[n], x, w] for n, (x, w) in answer.items()}, open(os.path.join(keep, "answer.json"), "w"), indent=0)
    for n in sorted(ask, key=lambda n: names[n]):
        print("  %-28s 0x%-8X %s" % (n, names[n], ask[n]))
    if not a.apply:
        return 1 if ask else 0
    if ask:
        stop("find these by hand (scripts\\ghidra, research\\ghidra\\README-update.md) and write their new values into\n"
             "dd_offsets.h yourself, or rerun with a better source of evidence. Nothing was changed.")
    import coop
    stale = [i for i in map(coop.install_for, ("host", "guest", "guest2")) if build_id(os.path.join(coop.win64(i), "Darkest.exe"))[0] != new_id]
    if stale:
        stop("these test installs still hold the old game (tools\\Link-P2Install.ps1 renews them): " + ", ".join(stale))
    os.environ["DD_COOP_TRY_BUILD"] = new_id
    write_offsets(names, answer)
    if subprocess.call(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", os.path.join(ROOT, "Build.ps1"),
                        "-Dev", "-Install", "-ClonesOnly"]) != 0:
        stop("the build failed")
    print("quick tests: " + " ".join(QUICK), flush=True)
    if subprocess.call([sys.executable, os.path.join(HERE, "qt.py")] + QUICK) != 0:
        stop("a quick test failed: its logs are in research\\qt_<date>")
    state["passed"] = [new_id, source_print()]
    json.dump(state, open(STATE, "w"))
    print("\nPASSED on game version %s. Look at the log of one fight, then: python tools\\update_game.py --accept" % new_id)
    return 0


if __name__ == "__main__":
    sys.exit(main())
