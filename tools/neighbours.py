#!/usr/bin/env python3
"""neighbours.py -- print strings in *binary order* around a needle.

strings_ascii.txt is sorted, which destroys locality. Compilers pool related
literals together, so the strings physically adjacent to a known one (e.g. the
dev command-line flag "firstroombattle") are usually its siblings -- the rest of
the flag table, the rest of an enum's names, and so on.

Usage:  python neighbours.py <needle> [context_count] [min_len]
"""
import re
import sys
import os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rig  # noqa: E402  (where the game installs are)

EXE = rig.EXE


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return
    needle = sys.argv[1].encode()
    ctx = int(sys.argv[2]) if len(sys.argv) > 2 else 25
    minlen = int(sys.argv[3]) if len(sys.argv) > 3 else 3

    data = open(EXE, "rb").read()
    pattern = ("[ -~]{%d,}" % minlen).encode()
    hits = [(m.start(), m.group()) for m in re.finditer(pattern, data)]

    for i, (off, s) in enumerate(hits):
        if needle in s:
            lo, hi = max(0, i - ctx), min(len(hits), i + ctx + 1)
            print("\n===== match at file offset 0x%X: %r =====" % (off, s.decode()))
            for j in range(lo, hi):
                mark = ">>" if j == i else "  "
                print("%s 0x%08X  %s" % (mark, hits[j][0], hits[j][1].decode()))


if __name__ == "__main__":
    main()
