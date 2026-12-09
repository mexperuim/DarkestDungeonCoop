r"""Check a built DLL has the Windows exploit mitigations switched on.

    python tools\check_hardening.py build\dbghelp.dll

ASLR (DYNAMIC_BASE, HIGH_ENTROPY_VA), DEP (NX_COMPAT), stack cookies (/GS: the load
config's SecurityCookie) are required. Control Flow Guard is reported; it is required
only with --require-cfg.
"""
import struct
import sys


def main(argv):
    path = [a for a in argv[1:] if not a.startswith("--")][0]
    b = open(path, "rb").read()
    pe = struct.unpack_from("<I", b, 0x3C)[0]
    if b[pe:pe + 4] != b"PE\0\0":
        raise SystemExit("not a PE file")
    opt = pe + 24
    magic = struct.unpack_from("<H", b, opt)[0]
    if magic != 0x20B:
        raise SystemExit("not a 64-bit image")
    chars = struct.unpack_from("<H", b, opt + 70)[0]
    # data directories start at opt+112 for PE32+; load config is entry 10
    lc_rva, lc_size = struct.unpack_from("<II", b, opt + 112 + 10 * 8)
    nsec = struct.unpack_from("<H", b, pe + 6)[0]
    sec = opt + struct.unpack_from("<H", b, pe + 20)[0]

    def off(rva):
        for i in range(nsec):
            vs, va, rawsz, raw = struct.unpack_from("<IIII", b, sec + i * 40 + 8)
            if va <= rva < va + max(vs, rawsz):
                return raw + rva - va
        return None

    cookie = guard = 0
    if lc_rva:
        o = off(lc_rva)
        size = struct.unpack_from("<I", b, o)[0]
        if size >= 0x60:
            cookie = struct.unpack_from("<Q", b, o + 0x58)[0]
        if size >= 0x94:
            guard = struct.unpack_from("<I", b, o + 0x90)[0]

    checks = [
        ("ASLR (DYNAMIC_BASE)", bool(chars & 0x40), True),
        ("64-bit ASLR (HIGH_ENTROPY_VA)", bool(chars & 0x20), True),
        ("DEP (NX_COMPAT)", bool(chars & 0x100), True),
        ("stack cookies (/GS)", cookie != 0, True),
        ("Control Flow Guard", bool(chars & 0x4000) and bool(guard & 0x100), "--require-cfg" in argv),
    ]
    bad = 0
    for name, ok, required in checks:
        print("  %-32s %s" % (name, "yes" if ok else ("NO" if required else "no (not required)")))
        bad += (not ok) and bool(required)
    print("hardening: %s" % ("OK" if not bad else "%d missing" % bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
