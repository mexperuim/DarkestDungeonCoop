r"""Which instructions reference an rva rip-relatively?  python tools\rip_refs.py <exe> <rva> [<rva> ...]
Byte scan of .text for disp32 with target = end + disp (end = disp+4, +1 or +4 for a trailing
immediate), then each hit is confirmed by disassembling its function. Prints rva + instruction."""
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from port_bytes import Image  # noqa: E402


def refs(img, target):
    sec = [s for s in img.sections if s["n"] == ".text"][0]
    va, raw = sec["va"], img.d[sec["ra"]:sec["ra"] + sec["rsz"]]
    d = np.frombuffer(raw, dtype=np.uint8)
    out = set()
    n = len(raw) - 4
    disp = (d[0:n].astype(np.int64) | (d[1:n + 1].astype(np.int64) << 8) |
            (d[2:n + 2].astype(np.int64) << 16) | (d[3:n + 3].astype(np.int64) << 24))
    disp = np.where(disp >= 1 << 31, disp - (1 << 32), disp)
    pos = np.arange(n, dtype=np.int64) + va
    for extra in (0, 1, 2, 4):
        hit = np.nonzero(pos + 4 + extra + disp == target)[0]
        for h in hit:
            r = int(pos[h])
            f = img.func_of(r)
            if not f:
                continue
            for ins in img.insns(f[0], f[1]):
                if ins.address <= r < ins.address + ins.size and "rip" in ins.op_str:
                    out.add((ins.address, "%s %s" % (ins.mnemonic, ins.op_str), f[0]))
    return sorted(out)


def main():
    img = Image(sys.argv[1])
    for t in sys.argv[2:]:
        print("== %s" % t)
        for a, s, f in refs(img, int(t, 16)):
            print("  %8X  (fn %X)  %s" % (a, f, s))


if __name__ == "__main__":
    main()
