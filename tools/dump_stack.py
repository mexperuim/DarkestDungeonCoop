"""Print the probable call stack of the crashing thread in a ddcoop crash dump.

    python tools\\dump_stack.py <ddcoop-crash-....dmp> [depth]

The mod writes its own minidumps (crashinfo.cpp) because Windows does not
always keep one. There is no debugger on this PC, so this reads the dump
directly: the exception record, the faulting thread's registers, and every
value on its stack that points into a loaded module's code -- the same
"probable return addresses" the log prints, but as deep as asked and for every
module, not just Darkest.exe. Paste a Darkest.exe rva into
scripts\\ghidra\\Run-GhidraScript.ps1 DecompileAt.java -Args 140XXXXXX.
"""
import struct
import sys


def u32(b, o):
    return struct.unpack_from("<I", b, o)[0]


def u64(b, o):
    return struct.unpack_from("<Q", b, o)[0]


def main(argv):
    path = argv[1]
    depth = int(argv[2]) if len(argv) > 2 else 40
    d = open(path, "rb").read()
    if d[:4] != b"MDMP":
        print("not a minidump")
        return 1
    nstreams, dir_rva = u32(d, 8), u32(d, 12)
    streams = {}
    for i in range(nstreams):
        o = dir_rva + i * 12
        streams.setdefault(u32(d, o), (u32(d, o + 4), u32(d, o + 8)))

    def mdstring(rva):
        n = u32(d, rva)
        return d[rva + 4: rva + 4 + n].decode("utf-16-le", "replace")

    # modules (stream 4)
    mods = []
    size, rva = streams[4]
    for i in range(u32(d, rva)):
        o = rva + 4 + i * 108
        base, msize, name_rva = u64(d, o), u32(d, o + 8), u32(d, o + 20)
        name = mdstring(name_rva).split("\\")[-1]
        mods.append((base, base + msize, name))

    def where(a):
        for lo, hi, n in mods:
            if lo <= a < hi:
                return n, a - lo
        return None, None

    # memory ranges (stream 5, and 9 for full-memory dumps)
    ranges = []
    if 5 in streams:
        size, rva = streams[5]
        for i in range(u32(d, rva)):
            o = rva + 4 + i * 16
            ranges.append((u64(d, o), u32(d, o + 8), u32(d, o + 12)))
    if 9 in streams:
        size, rva = streams[9]
        n, base_rva = u64(d, rva), u64(d, rva + 8)
        cur = base_rva
        for i in range(n):
            o = rva + 16 + i * 16
            start, sz = u64(d, o), u64(d, o + 8)
            ranges.append((start, sz, cur))
            cur += sz

    def read(a, n):
        for start, sz, r in ranges:
            if start <= a and a + n <= start + sz:
                return d[r + (a - start): r + (a - start) + n]
        return None

    # exception (stream 6)
    size, rva = streams[6]
    tid = u32(d, rva)
    code, addr = u32(d, rva + 8), u64(d, rva + 8 + 16)
    # ThreadId, alignment, MINIDUMP_EXCEPTION (152 bytes), then the context's location.
    ctx_size, ctx_rva = u32(d, rva + 8 + 152), u32(d, rva + 8 + 152 + 4)
    ctx = d[ctx_rva: ctx_rva + ctx_size]
    rsp, rip = u64(ctx, 0x98), u64(ctx, 0xF8)
    n, off = where(addr)
    print("thread %u: exception 0x%08X at %016X%s" % (
        tid, code, addr, "  (%s+0x%X)" % (n, off) if n else "  (not in any module)"))
    regs = ["rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi"]
    print("  " + "  ".join("%s=%016X" % (r, u64(ctx, 0x78 + 8 * i)) for i, r in enumerate(regs)))
    n, off = where(rip)
    print("  rip=%016X %s" % (rip, "(%s+0x%X)" % (n, off) if n else ""))

    shown = 0
    a = rsp
    while shown < depth and a < rsp + 0x10000:
        b = read(a, 8)
        if b is None:
            break
        v = u64(b, 0)
        n, off = where(v)
        if n and n.lower() in ("darkest.exe", "dbghelp.dll") or (n and off and shown < depth and
                                                                 not n.lower().endswith(".drv")):
            print("  [rsp+%04X] %s+0x%X" % (a - rsp, n, off))
            shown += 1
        a += 8
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
