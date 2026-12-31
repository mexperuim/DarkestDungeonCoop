"""Do two builds of the mod hold the same code and data? For changes that must not change anything.

    python tools\\same_code.py <before.dll> <after.dll>

Compares every section, with the linker's build time (in the headers and the debug and export
directories) left out. A refactor that only moves constants or comments must come out the same.
"""
import struct
import sys


def sections(path):
    b = bytearray(open(path, "rb").read())
    pe = struct.unpack_from("<I", b, 0x3C)[0]
    n = struct.unpack_from("<H", b, pe + 6)[0]
    opt = pe + 24
    first = opt + struct.unpack_from("<H", b, pe + 20)[0]
    secs = [struct.unpack_from("<8sIIII", b, first + 40 * i) for i in range(n)]

    def at(rva):
        return next((raw + rva - va for _, vs, va, rs, raw in secs if va <= rva < va + max(vs, rs)), None)
    stamp = struct.pack("<I", struct.unpack_from("<I", b, pe + 8)[0])
    for d in (0, 6):                       # export and debug directories carry the time too
        rva, size = struct.unpack_from("<II", b, opt + 112 + 8 * d)
        if rva and size:
            o = at(rva)
            for k in range(o, o + size - 3):
                if b[k:k + 4] == stamp:
                    b[k:k + 4] = b"\0\0\0\0"
    return {name.rstrip(b"\0").decode(): bytes(b[raw:raw + rs]) for name, vs, va, rs, raw in secs}


def main(a, b):
    x, y = sections(a), sections(b)
    diff = [n for n in sorted(set(x) | set(y)) if x.get(n) != y.get(n)]
    for n in diff:
        p, q = x.get(n, b""), y.get(n, b"")
        print("%s: %d and %d bytes, %d differ" % (n, len(p), len(q), sum(i != j for i, j in zip(p, q)) + abs(len(p) - len(q))))
    print("SAME" if not diff else "DIFFERENT")
    return 1 if diff else 0


if __name__ == "__main__":
    sys.exit(main(*sys.argv[1:3]))
