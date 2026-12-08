#!/usr/bin/env python3
"""imports.py -- list the exact functions Darkest.exe imports from each DLL.

Used to pick a proxy-DLL load vector: the smallest imported surface that lives
in the game folder (or is not a KnownDLL) is the cheapest thing to stand in
front of.
"""
import struct
import sys
import os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rig  # noqa: E402  (where the game installs are)

DEFAULT_EXE = rig.EXE


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_EXE
    d = open(path, "rb").read()
    e = struct.unpack_from("<I", d, 0x3C)[0]
    nsec = struct.unpack_from("<H", d, e + 6)[0]
    opt = e + 24
    opt_size = struct.unpack_from("<H", d, e + 20)[0]
    ndirs = struct.unpack_from("<I", d, opt + 108)[0]
    dirs = [struct.unpack_from("<II", d, opt + 112 + 8 * i) for i in range(ndirs)]
    secs = []
    so = opt + opt_size
    for i in range(nsec):
        o = so + 40 * i
        vsz, va, rsz, raw = struct.unpack_from("<IIII", d, o + 8)
        secs.append((va, vsz, raw, rsz))

    def r2o(rva):
        for va, vsz, raw, rsz in secs:
            if va <= rva < va + max(vsz, rsz):
                return raw + (rva - va)
        return None

    def cstr(off):
        return d[off:d.index(b"\0", off)].decode("ascii", "replace")

    o = r2o(dirs[1][0])
    total = 0
    while True:
        ilt, ts, fc, name_rva, iat = struct.unpack_from("<IIIII", d, o)
        if name_rva == 0:
            break
        dll = cstr(r2o(name_rva))
        thunk = r2o(ilt or iat)
        funcs = []
        while True:
            v = struct.unpack_from("<Q", d, thunk)[0]
            if v == 0:
                break
            if v & (1 << 63):
                funcs.append("#%d (ordinal)" % (v & 0xFFFF))
            else:
                funcs.append(cstr(r2o(v & 0x7FFFFFFF) + 2))
            thunk += 8
        total += len(funcs)
        print("%-32s %3d" % (dll, len(funcs)))
        if len(funcs) <= 12:
            for f in funcs:
                print("      %s" % f)
        o += 20
    print("total imported functions: %d" % total)


if __name__ == "__main__":
    main()
