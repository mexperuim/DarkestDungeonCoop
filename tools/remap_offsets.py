"""Rewrite the mod's engine addresses for a new game build.

    python tools\\remap_offsets.py <mapping.txt> [--apply]

<mapping.txt> is MatchSignatures.java's output ("<oldRva> <newRva> <kind> <confidence> ...").
For data RVAs several lines may exist (one per referencing instruction); they must
agree, or the address is reported as a conflict and left alone.

Only literal hex values found by the inventory scan are rewritten, and only on
the lines where they occur (file:line recorded at scan time), so an unrelated
constant that happens to share the digits is never touched. Without --apply this
prints what it would change and exits non-zero if anything is unmatched.

WHY THIS EXISTS: a Steam update (2026-09-14, build 6AA18626) moved every
function and global. Names from leaked symbols belong to other builds; the code
itself, with operands masked, is what survives an update.
"""
import os
import re
import sys
from collections import defaultdict

SRC = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "DDCoop", "src")
HEX = re.compile(r"0x([0-9A-Fa-f]{5,8})(u?)\b")


def load_mapping(path):
    seen = defaultdict(set)
    notes = defaultdict(list)
    for line in open(path, encoding="utf-8"):
        t = line.split()
        if len(t) < 3:
            continue
        old, new, kind = t[0].upper(), t[1].upper(), t[2]
        notes[old].append(" ".join(t[2:]))
        if new != "?":
            seen[old].add(new)
    mapping, problems = {}, {}
    for old in notes:
        if len(seen[old]) == 1:
            mapping[old] = next(iter(seen[old]))
        elif not seen[old]:
            problems[old] = "unmatched: " + " | ".join(notes[old])
        else:
            problems[old] = "conflict: " + ", ".join(sorted(seen[old])) + " (" + " | ".join(notes[old]) + ")"
    return mapping, problems


def scan():
    """Every in-range hex literal in the sources: value -> [(file, line_no)]."""
    where = defaultdict(list)
    for name in sorted(os.listdir(SRC)):
        if not name.endswith((".cpp", ".h")):
            continue
        with open(os.path.join(SRC, name), encoding="utf-8", errors="replace") as f:
            for no, text in enumerate(f, 1):
                for m in HEX.finditer(text):
                    v = int(m.group(1), 16)
                    if 0x100000 <= v < 0x3000000:
                        where["%X" % v].append((name, no))
    return where


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    apply = "--apply" in argv
    mapping, problems = load_mapping(argv[1])
    where = scan()

    missing = [v for v in where if v not in mapping and v not in problems]
    for v in sorted(problems):
        print("PROBLEM %s: %s" % (v, problems[v]))
    for v in sorted(missing):
        print("NOT IN MAPPING %s at %s" % (v, ", ".join("%s:%d" % w for w in where[v])))

    edits = defaultdict(dict)   # file -> {line_no: new_text}
    changed = 0
    for v, locs in where.items():
        if v not in mapping:
            continue
        new = mapping[v]
        for name, no in locs:
            path = os.path.join(SRC, name)
            lines = edits[name] or None
            if not lines:
                with open(path, encoding="utf-8", errors="replace", newline="") as f:
                    edits[name] = dict(enumerate(f.read().split("\n"), 1))
            text = edits[name][no]
            def repl(m, v=v, new=new):
                if "%X" % int(m.group(1), 16) != v:
                    return m.group(0)
                digits = new if m.group(1).isupper() or not m.group(1).isalpha() else new.lower()
                return "0x" + digits.rjust(len(m.group(1)), "0") + m.group(2)
            updated = HEX.sub(repl, text)
            if updated != text:
                if v != new:
                    print("%s:%d  %s -> %s" % (name, no, v, new))
                    changed += 1
                edits[name][no] = updated
    if apply:
        for name, lines in edits.items():
            path = os.path.join(SRC, name)
            with open(path, "w", encoding="utf-8", newline="") as f:
                f.write("\n".join(lines[k] for k in sorted(lines)))
        print("applied %d change(s)" % changed)
    else:
        print("%d change(s) would be made (dry run)" % changed)
    return 1 if (problems or missing) else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
