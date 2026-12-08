#!/usr/bin/env python3
"""find_xrefs.py -- which functions reference a given string?

Same chain the mod's runtime resolver uses, run offline:

    find the string in .rdata
      -> find RIP-relative instructions in .text that point at it
        -> map each to its enclosing function via the .pdata unwind table

Useful when Ghidra has not defined a string as data (for example when it sits
in the middle of a larger literal blob, as the assert format string does inside
the two-digit lookup table) and so shows no cross references for it.

Usage:
    python find_xrefs.py "Assert Failed:"
    python find_xrefs.py --exact "Rules_Initialize - %f\\n"
"""
import re
import struct
import sys

import os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rig  # noqa: E402  (where the game installs are)
EXE = os.environ.get("DD_EXE", rig.EXE)
IMAGE_BASE = 0x140000000

# lea/mov forms MSVC emits for "address of a literal"
FORMS = [b"\x48\x8d\x0d", b"\x48\x8d\x15", b"\x48\x8d\x05", b"\x4c\x8d\x05",
         b"\x4c\x8d\x0d", b"\x48\x8d\x3d", b"\x48\x8d\x35", b"\x48\x8b\x05"]


def sections(d):
    e = struct.unpack_from("<I", d, 0x3C)[0]
    nsec = struct.unpack_from("<H", d, e + 6)[0]
    opt = e + 24
    osz = struct.unpack_from("<H", d, e + 20)[0]
    ndirs = struct.unpack_from("<I", d, opt + 108)[0]
    dirs = [struct.unpack_from("<II", d, opt + 112 + 8 * i) for i in range(ndirs)]
    out = []
    for i in range(nsec):
        o = opt + osz + 40 * i
        name = d[o:o + 8].rstrip(b"\0").decode("ascii", "replace")
        vsz, va, rsz, raw = struct.unpack_from("<IIII", d, o + 8)
        out.append((name, va, vsz, raw, rsz))
    return out, dirs


def main():
    args = [a for a in sys.argv[1:] if a != "--exact"]
    if not args:
        print(__doc__)
        return
    needle = args[0].encode().decode("unicode_escape").encode("latin-1")

    d = open(EXE, "rb").read()
    secs, dirs = sections(d)

    def rva_to_off(rva):
        for _n, va, vsz, raw, rsz in secs:
            if va <= rva < va + max(vsz, rsz):
                return raw + (rva - va)
        return None

    def off_to_rva(off):
        for _n, va, vsz, raw, rsz in secs:
            if raw <= off < raw + rsz:
                return va + (off - raw)
        return None

    text = next(s for s in secs if s[0] == ".text")
    _n, text_va, text_vsz, text_raw, text_rsz = text

    # 1. every occurrence of the string
    hits = [m.start() for m in re.finditer(re.escape(needle), d)]
    if not hits:
        print("string not found")
        return
    print("found %d occurrence(s) of %r" % (len(hits), needle.decode("latin-1")))

    targets = {}
    for off in hits:
        rva = off_to_rva(off)
        if rva:
            targets[rva] = off
            print("  at rva 0x%X (va 0x%X)" % (rva, IMAGE_BASE + rva))

    # 2. .pdata function table, for mapping an address to its function
    pdata_rva, pdata_size = dirs[3]
    poff = rva_to_off(pdata_rva)
    funcs = []
    for i in range(pdata_size // 12):
        b, e, _u = struct.unpack_from("<III", d, poff + 12 * i)
        if b == 0:
            break
        funcs.append((b, e))
    funcs.sort()

    def func_of(rva):
        lo, hi = 0, len(funcs)
        while lo < hi:
            mid = (lo + hi) // 2
            if rva < funcs[mid][0]:
                hi = mid
            elif rva >= funcs[mid][1]:
                lo = mid + 1
            else:
                return funcs[mid][0]
        return None

    # 3. scan .text for RIP-relative references
    print("\nreferencing functions:")
    found = {}
    body = d[text_raw:text_raw + text_rsz]
    for form in FORMS:
        start = 0
        while True:
            i = body.find(form, start)
            if i < 0:
                break
            start = i + 1
            disp = struct.unpack_from("<i", body, i + 3)[0]
            rip = text_va + i + 7
            tgt = rip + disp
            if tgt in targets:
                site = text_va + i
                f = func_of(site)
                if f is not None and f not in found:
                    found[f] = site
                    print("  function rva 0x%X (va 0x%X)   ref at 0x%X" %
                          (f, IMAGE_BASE + f, IMAGE_BASE + site))
    if not found:
        print("  none -- the string may be reached by computed address")


if __name__ == "__main__":
    main()


def find_callers(target_rva):
    """Scan .text for `call rel32` instructions targeting target_rva."""
    d = open(EXE, "rb").read()
    secs, dirs = sections(d)
    text = next(s for s in secs if s[0] == ".text")
    _n, va, vsz, raw, rsz = text
    body = d[raw:raw + rsz]
    out = []
    i = 0
    while True:
        i = body.find(b"\xe8", i)
        if i < 0 or i + 5 > len(body):
            break
        rel = struct.unpack_from("<i", body, i + 1)[0]
        if va + i + 5 + rel == target_rva:
            out.append(va + i)
        i += 1
    return out
