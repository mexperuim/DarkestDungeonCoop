"""Did a game update move STRUCT FIELDS, not just functions?

    python tools\\offset_diff.py <old_decomp.txt> <new_decomp.txt> [map.txt]

Both inputs are DecompileAt.java outputs holding the same functions in the same
order (old build, new build). For each pair, the decompiled text is reduced to its
sequence of small hex constants -- field offsets such as "+ 0x5118" or "[0x1d8]"
-- and the two sequences are compared. Function and global addresses are ignored
(they are expected to move). Any difference is printed with a few lines of context
from both sides: that is where a field offset the mod relies on may have changed.
"""
import difflib
import re
import sys

SECTION = re.compile(r"^================ (?:0x)?([0-9a-fA-F]+) ================$")
CONST = re.compile(r"0x([0-9a-fA-F]{1,5})\b")


def sections(path):
    out, cur, name = [], None, None
    for line in open(path, encoding="utf-8", errors="replace"):
        m = SECTION.match(line.strip())
        if m:
            if cur is not None:
                out.append((name, cur))
            name, cur = m.group(1), []
            continue
        if cur is not None:
            cur.append(line.rstrip("\n"))
    if cur is not None:
        out.append((name, cur))
    return out


def consts(lines):
    seq = []
    for no, text in enumerate(lines):
        if text.lstrip().startswith(("/*", "//", "name:", "size:")):
            continue
        for m in CONST.finditer(text):
            v = int(m.group(1), 16)
            if v >= 8:                      # 0..7 are loop counters and flags
                seq.append((v, no))
    return seq


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    old, new = sections(argv[1]), sections(argv[2])
    if len(old) != len(new):
        print("different number of functions: %d vs %d" % (len(old), len(new)))
    bad = 0
    for (on, ol), (nn, nl) in zip(old, new):
        a, b = consts(ol), consts(nl)
        av, bv = [v for v, _ in a], [v for v, _ in b]
        if av == bv:
            print("same   %s -> %s  (%d offsets)" % (on, nn, len(av)))
            continue
        bad += 1
        print("DIFFER %s -> %s  (%d vs %d offsets)" % (on, nn, len(av), len(bv)))
        sm = difflib.SequenceMatcher(a=av, b=bv, autojunk=False)
        for tag, i1, i2, j1, j2 in sm.get_opcodes():
            if tag == "equal":
                continue
            olds = ", ".join("0x%X" % v for v in av[i1:i2])
            news = ", ".join("0x%X" % v for v in bv[j1:j2])
            print("   %s: old [%s]  new [%s]" % (tag, olds, news))
            if i1 < len(a):
                print("      old line: %s" % ol[a[i1][1]].strip()[:140])
            if j1 < len(b):
                print("      new line: %s" % nl[b[j1][1]].strip()[:140])
    print("%d of %d functions differ" % (bad, min(len(old), len(new))))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
