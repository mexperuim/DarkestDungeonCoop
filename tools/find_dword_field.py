#!/usr/bin/env python3
"""find_dword_field.py -- who reads/writes a 32-bit struct field?

find_field_access.py only classifies byte and qword operands, so a 32-bit field
is invisible to it. The battle state at Battle+0x288 is an int32, which is why
searching for it there returned only unrelated qword hits from other objects
that happen to have something at the same offset.

Matches the x86-64 encodings MSVC emits for a dword access with a disp32:

    8B /r   mov r32, [reg+disp32]
    89 /r   mov [reg+disp32], r32
    C7 /0   mov [reg+disp32], imm32
    83 /r   alu dword [reg+disp32], imm8     (cmp/add/and/...)
    81 /r   alu dword [reg+disp32], imm32
    3B /r   cmp r32, [reg+disp32]
    39 /r   cmp [reg+disp32], r32

A REX prefix with the W bit set (0x48-0x4F) means 64-bit, so those are skipped --
that is exactly what the qword-only tool was reporting.

Usage:
    python find_dword_field.py 0x288
    python find_dword_field.py 0x288 --map ..\\research\\symbol_map_current.tsv
"""
import argparse
import bisect
import struct
import os
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rig  # noqa: E402  (where the game installs are)

EXE = rig.EXE
MAP = os.path.join(rig.REPO, r"research\symbol_map_current.tsv")
IMAGE_BASE = 0x140000000

OPS = {
    0x8B: ("read ", "mov r32, dword [reg+off]"),
    0x89: ("write", "mov dword [reg+off], r32"),
    0xC7: ("write", "mov dword [reg+off], imm32"),
    0x83: ("rmw  ", "alu dword [reg+off], imm8"),
    0x81: ("rmw  ", "alu dword [reg+off], imm32"),
    0x3B: ("read ", "cmp r32, dword [reg+off]"),
    0x39: ("read ", "cmp dword [reg+off], r32"),
}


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
    ap = argparse.ArgumentParser()
    ap.add_argument("offset")
    ap.add_argument("--map", default=MAP)
    ap.add_argument("--exe", default=EXE)
    args = ap.parse_args()
    target = int(args.offset, 0)

    d = open(args.exe, "rb").read()
    secs, dirs = sections(d)

    def rva_to_off(rva):
        for _n, va, vsz, raw, rsz in secs:
            if va <= rva < va + max(vsz, rsz):
                return raw + (rva - va)
        return None

    text = next(s for s in secs if s[0] == ".text")
    _n, tva, _tvsz, traw, trsz = text
    body = d[traw:traw + trsz]

    # .pdata, for attributing a hit to a function
    pdata_rva, pdata_size = dirs[3]
    poff = rva_to_off(pdata_rva)
    funcs = []
    for i in range(pdata_size // 12):
        b, e, _u = struct.unpack_from("<III", d, poff + 12 * i)
        if b == 0:
            break
        funcs.append((b, e))
    funcs.sort()
    starts = [f[0] for f in funcs]

    def func_of(rva):
        i = bisect.bisect_right(starts, rva) - 1
        if i >= 0 and funcs[i][0] <= rva < funcs[i][1]:
            return funcs[i][0]
        return None

    names = {}
    try:
        for line in open(args.map, encoding="utf-8", errors="ignore").read().splitlines()[1:]:
            p = line.split("\t")
            if len(p) >= 3:
                names[int(p[0], 16) - IMAGE_BASE] = p[2]
    except OSError:
        pass

    disp = struct.pack("<i", target)
    print("scanning .text for dword accesses at +0x%X  (%d named functions)" % (target, len(names)))

    hits = 0
    i = 0
    while True:
        i = body.find(disp, i)
        if i < 0:
            break
        start = i
        i += 1
        if start < 2:
            continue
        modrm = body[start - 1]
        # mod=10 (disp32 follows) and rm != 100 (no SIB byte in between)
        if (modrm & 0xC0) != 0x80 or (modrm & 0x07) == 0x04:
            continue
        op = body[start - 2]
        if op not in OPS:
            continue
        # REX.W => 64-bit, which is the qword case the other tool already covers
        if start >= 3 and 0x48 <= body[start - 3] <= 0x4F and (body[start - 3] & 0x08):
            continue

        site = tva + start - 2
        kind, desc = OPS[op]
        f = func_of(site)
        nm = names.get(f, "<unnamed>") if f is not None else "<no function>"
        print("  %s %012X  %-32s in %s" % (kind, IMAGE_BASE + site, desc, nm))
        hits += 1

    print("%d hit(s)" % hits)


if __name__ == "__main__":
    main()
