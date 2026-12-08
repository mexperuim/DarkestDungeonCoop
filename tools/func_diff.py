"""What did a game update change? Instruction-level diff of functions between builds.

    python tools\\func_diff.py <old.exe> <new.exe> --map map_bytes.txt --all
        every .pdata function whose masked body changed (pairs found by the
        region shifts in the map), with a one-line summary each
    python tools\\func_diff.py <old.exe> <new.exe> OLD=NEW [OLD=NEW ...]
        side-by-side instruction diff of the given function pairs (hex rvas;
        either may be any address inside the function)

Operands that are addresses are masked (call targets, RIP displacements) so only
real edits show; immediates and struct field offsets are NOT masked here, because
a moved field offset is exactly what we are looking for.
"""
import argparse
import bisect
import difflib
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from port_bytes import Image  # noqa: E402


def text(img, b, e):
    """One string per instruction, with address-like operands neutralised."""
    out = []
    for ins in img.insns(b, e):
        enc = ins.encoding
        ops = ins.op_str
        if ins.mnemonic.startswith(("call", "j")) and enc.imm_size:
            ops = "<rel>"
        elif enc.disp_size == 4 and "rip" in ops:
            i = ops.find("[rip")
            j = ops.find("]", i)
            ops = ops[:i] + "[rip+<d>]" + ops[j + 1:]
        out.append((ins.address, "%s %s" % (ins.mnemonic, ops)))
    return out


def load_shifts(path):
    """Region shift ladder from the code lines of a port map: [(old_rva, delta)]."""
    pts = []
    for line in open(path, encoding="utf-8"):
        t = line.split()
        if len(t) >= 3 and t[1] != "?" and t[2] == "code":
            pts.append((int(t[0], 16), int(t[1], 16) - int(t[0], 16)))
    pts.sort()
    return pts


def diff_pair(old, new, ob, oe, nb, ne, ctx=3, out=sys.stdout):
    a, b = text(old, ob, oe), text(new, nb, ne)
    sm = difflib.SequenceMatcher(a=[x[1] for x in a], b=[x[1] for x in b], autojunk=False)
    print("--- old %X..%X (%d insns)   new %X..%X (%d insns)   similarity %.3f"
          % (ob, oe, len(a), nb, ne, len(b), sm.ratio()), file=out)
    for tag, i1, i2, j1, j2 in sm.get_opcodes():
        if tag == "equal":
            continue
        lo_a, lo_b = max(0, i1 - ctx), max(0, j1 - ctx)
        print("  @@ old #%d  new #%d  (%s)" % (i1, j1, tag), file=out)
        for k in range(lo_a, i1):
            print("       %8X  %s" % (a[k][0], a[k][1]), file=out)
        for k in range(i1, i2):
            print("   -   %8X  %s" % (a[k][0], a[k][1]), file=out)
        for k in range(j1, j2):
            print("   +   %8X  %s" % (b[k][0], b[k][1]), file=out)
        for k in range(i2, min(len(a), i2 + ctx)):
            print("       %8X  %s" % (a[k][0], a[k][1]), file=out)
    return sm.ratio()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("old")
    ap.add_argument("new")
    ap.add_argument("pairs", nargs="*")
    ap.add_argument("--map")
    ap.add_argument("--all", action="store_true")
    a = ap.parse_args()
    old, new = Image(a.old), Image(a.new)

    for p in a.pairs:
        o, n = (int(x, 16) for x in p.split("="))
        of, nf = old.func_of(o), new.func_of(n)
        if not of or not nf:
            print("%s: no .pdata function (old %s new %s)" % (p, of, nf))
            continue
        diff_pair(old, new, of[0], of[1], nf[0], nf[1])
        print()

    if a.all:
        # Align the two builds' function lists on masked-body hashes, like a text
        # diff of two files whose lines are functions. Anything outside an equal
        # run was edited, added, removed or moved out of order.
        import hashlib

        def hashes(img):
            return [hashlib.blake2b(img.sig(b, e)[0], digest_size=8).digest() for b, e in img.funcs]
        ho, hn = hashes(old), hashes(new)
        sm = difflib.SequenceMatcher(a=ho, b=hn, autojunk=False)
        same = 0
        blocks = []
        for tag, i1, i2, j1, j2 in sm.get_opcodes():
            if tag == "equal":
                same += i2 - i1
                continue
            blocks.append((tag, i1, i2, j1, j2))
        print("functions: old %d new %d  identical after masking %d  in %d changed block(s)"
              % (len(ho), len(hn), same, len(blocks)))
        for tag, i1, i2, j1, j2 in blocks:
            of = old.funcs[i1:i2]
            nf = new.funcs[j1:j2]
            print("  %-7s old[%d:%d] %s   new[%d:%d] %s" % (
                tag, i1, i2, " ".join("%X(%X)" % (b, e - b) for b, e in of[:6]) + (" ..." if len(of) > 6 else ""),
                j1, j2, " ".join("%X(%X)" % (b, e - b) for b, e in nf[:6]) + (" ..." if len(nf) > 6 else "")))

if __name__ == "__main__":
    main()
