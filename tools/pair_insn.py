r"""Where did this instruction go?  python tools\pair_insn.py <old.exe> <new.exe> OLDRVA [OLDRVA ...]
Pairs the enclosing function across builds (same .pdata hash alignment as func_diff.py --all, then
nearest size inside a changed block), aligns the instructions with addresses/offsets masked, and
prints the new rva of each given instruction with both instructions and the rip targets."""
import bisect
import difflib
import hashlib
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from port_bytes import Image  # noqa: E402
from field_shift import insns  # noqa: E402


def func_pairs(old, new):
    def hashes(img):
        return [hashlib.blake2b(img.sig(b, e)[0], digest_size=8).digest() for b, e in img.funcs]
    sm = difflib.SequenceMatcher(a=hashes(old), b=hashes(new), autojunk=False)
    pairs = {}
    for tag, i1, i2, j1, j2 in sm.get_opcodes():
        if tag == "equal" or (tag == "replace" and i2 - i1 == j2 - j1):
            for k in range(i2 - i1):
                pairs[old.funcs[i1 + k]] = new.funcs[j1 + k]
        elif tag == "replace":
            j = j1
            for f in old.funcs[i1:i2]:
                if j >= j2:
                    break
                size = f[1] - f[0]
                k = min(range(j, j2), key=lambda q: abs((new.funcs[q][1] - new.funcs[q][0]) - size))
                pairs[f] = new.funcs[k]
                j = k + 1
    return pairs


def main():
    old, new = Image(sys.argv[1]), Image(sys.argv[2])
    pairs = func_pairs(old, new)
    for t in sys.argv[3:]:
        r = int(t, 16)
        f = old.func_of(r)
        if not f or f not in pairs:
            print("%X: no paired function (old fn %s)" % (r, f))
            continue
        g = pairs[f]
        x, y = insns(old, *f), insns(new, *g)
        m = difflib.SequenceMatcher(a=[q[1] for q in x], b=[q[1] for q in y], autojunk=False)
        i = next((k for k, q in enumerate(x) if q[0] == r), None)
        hit = None
        if i is not None:
            for tag, i1, i2, j1, j2 in m.get_opcodes():
                if i1 <= i < i2 and tag in ("equal", "replace") and i2 - i1 == j2 - j1:
                    hit = y[j1 + i - i1]
        print("%X in fn %X..%X -> fn %X..%X (sim %.3f)" % (r, f[0], f[1], g[0], g[1], m.ratio()))
        if i is None:
            print("   (not an instruction start)")
        else:
            print("   old %8X  %s" % (x[i][0], x[i][3]))
            print("   new %8s  %s" % ("%X" % hit[0] if hit else "?", hit[3] if hit else "-"))


if __name__ == "__main__":
    main()
