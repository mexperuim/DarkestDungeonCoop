#!/usr/bin/env python3
"""entropy_scan.py -- find encrypted data files by Shannon entropy.

Plaintext JSON / .darkest sits around 4.4-5.0 bits per byte. Compressed or
encrypted data sits above ~7.9. This is how you tell, quickly and without
guessing, which of the game's data files are sealed.

Usage:
    python entropy_scan.py <dir> [<dir> ...]
    python entropy_scan.py --compare      # arena DLC vs campaign data
"""
import math
import os
import sys
from collections import Counter
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rig  # noqa: E402  (where the game installs are)

DD = os.path.join(rig.COMMON, r"DarkestDungeon")
DATA_EXT = {".json", ".darkest", ".xml", ".txt", ".csv", ".dm", ".art", ".info"}


def entropy(path, cap=1 << 20):
    try:
        with open(path, "rb") as f:
            data = f.read(cap)
    except OSError:
        return None, 0
    if not data:
        return None, 0
    counts = Counter(data)
    n = len(data)
    h = -sum((c / n) * math.log2(c / n) for c in counts.values())
    return h, n


def scan(root):
    out = []
    for dirpath, _dirs, files in os.walk(root):
        for name in files:
            if os.path.splitext(name)[1].lower() not in DATA_EXT:
                continue
            p = os.path.join(dirpath, name)
            h, n = entropy(p)
            if h is not None and n >= 64:
                out.append((h, n, os.path.relpath(p, root)))
    return out


def summarise(label, rows, threshold=7.5):
    if not rows:
        print("%-28s no data files found" % label)
        return
    hi = [r for r in rows if r[0] >= threshold]
    lo = [r for r in rows if r[0] < threshold]
    avg_lo = sum(r[0] for r in lo) / len(lo) if lo else float("nan")
    avg_hi = sum(r[0] for r in hi) / len(hi) if hi else float("nan")
    print("%-28s %4d files | %3d sealed (>=%.1f, avg %.2f) | %3d plaintext (avg %.2f)"
          % (label, len(rows), len(hi), threshold, avg_hi, len(lo), avg_lo))
    return hi


def main():
    if "--compare" in sys.argv or len(sys.argv) == 1:
        arena = scan(os.path.join(DD, "dlc", "1117860_arena_mp"))
        hi = summarise("arena DLC (1117860)", arena)

        campaign_roots = ["campaign", "heroes", "monsters", "dungeons", "raid", "shared",
                          "trinkets", "curios", "loot", "scripts", "modes", "effects", "upgrades"]
        campaign = []
        for r in campaign_roots:
            campaign += scan(os.path.join(DD, r))
        summarise("campaign data", campaign)

        if hi:
            print("\nsealed files in the arena DLC:")
            for h, n, rel in sorted(hi, key=lambda r: r[2]):
                print("  %.2f  %8d  %s" % (h, n, rel))
    else:
        for root in sys.argv[1:]:
            rows = scan(root)
            summarise(root, rows)
            for h, n, rel in sorted(rows, reverse=True)[:20]:
                print("  %.2f  %8d  %s" % (h, n, rel))


if __name__ == "__main__":
    main()
