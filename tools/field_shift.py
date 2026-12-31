"""Did a game update move struct fields? Old->new displacement table from changed functions.

    python tools\\field_shift.py <old.exe> <new.exe> [-o table.txt] [--disp 1210,428 ...]

Pairs the functions the update changed (same alignment as func_diff.py --all), aligns
each pair's instructions with field offsets AND immediates masked, and for every aligned
instruction compares the unmasked memory displacements. The table lists, per old
displacement, which new displacements it became and how often (and how often it stayed).
A field that moved shows as e.g. `1210 -> 1280 x41, =1210 x3`: one offset can belong to
several structs, so read the counts, then confirm the ones the mod uses with
`func_diff.py old new OLD=NEW` on a function that touches that struct.
--disp prints, for the given old displacements, every site (old rva -> new rva, insn).
"""
import argparse
import collections
import difflib
import hashlib
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from port_bytes import Image  # noqa: E402

MEM = re.compile(r"\[([^\]]*)\]")
DISP = re.compile(r"([+-]) (0x[0-9a-f]+|\d+)$")


def disp_of(mem):
    """Displacement of a non-rip memory operand, or None."""
    if "rip" in mem or "rsp" in mem or "rbp" in mem:
        return None
    m = DISP.search(mem)
    if not m:
        return 0
    v = int(m.group(2), 0)
    return -v if m.group(1) == "-" else v


def insns(img, b, e):
    out = []
    for ins in img.insns(b, e):
        ops = ins.op_str
        enc = ins.encoding
        if ins.mnemonic.startswith(("call", "j")) and enc.imm_size:
            ops = "<rel>"
        mems = MEM.findall(ops)
        masked = MEM.sub(lambda m: "[%s]" % DISP.sub("", m.group(1)).replace("rip +", "rip"), ops)
        plain = [int(x, 0) for x in re.findall(r"\b(0x[0-9a-f]+|\d+)\b", MEM.sub("", ops))]   # record sizes are these
        masked = re.sub(r"\b(0x[0-9a-f]+|\d+)\b", "#", masked)
        out.append((ins.address, ins.mnemonic + " " + masked, mems, ins.mnemonic + " " + ins.op_str, plain))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("old")
    ap.add_argument("new")
    ap.add_argument("-o", "--out")
    ap.add_argument("--disp", default="")
    ap.add_argument("--min", type=int, default=1)
    a = ap.parse_args()
    old, new = Image(a.old), Image(a.new)
    want = {int(x, 16) for x in a.disp.split(",") if x}

    def hashes(img):
        return [hashlib.blake2b(img.sig(b, e)[0], digest_size=8).digest() for b, e in img.funcs]
    sm = difflib.SequenceMatcher(a=hashes(old), b=hashes(new), autojunk=False)
    pairs = []
    for tag, i1, i2, j1, j2 in sm.get_opcodes():
        if tag == "replace" and i2 - i1 == j2 - j1:
            pairs += list(zip(old.funcs[i1:i2], new.funcs[j1:j2]))
        elif tag == "replace" and max(i2 - i1, j2 - j1) <= 40:
            # Uneven block: pair each old function with the new one closest in size,
            # in order (functions keep their order inside a block).
            j = j1
            for f in old.funcs[i1:i2]:
                if j >= j2:
                    break
                size = f[1] - f[0]
                k = min(range(j, j2), key=lambda q: abs((new.funcs[q][1] - new.funcs[q][0]) - size))
                if abs((new.funcs[k][1] - new.funcs[k][0]) - size) <= size // 4 + 16:
                    pairs.append((f, new.funcs[k]))
                    j = k + 1

    moved = collections.defaultdict(collections.Counter)   # old disp -> Counter(new disp)
    numbers = collections.defaultdict(collections.Counter)   # the same for plain numbers in the code
    sites = collections.defaultdict(list)
    for (ob, oe), (nb, ne) in pairs:
        x, y = insns(old, ob, oe), insns(new, nb, ne)
        m = difflib.SequenceMatcher(a=[t[1] for t in x], b=[t[1] for t in y], autojunk=False)
        if m.ratio() < 0.5:
            continue
        for tag, i1, i2, j1, j2 in m.get_opcodes():
            if tag != "equal":
                continue
            for k in range(i2 - i1):
                p, q = x[i1 + k], y[j1 + k]
                for no, nn in zip(p[4], q[4]):
                    if no >= 0x40:
                        numbers[no][nn] += 1
                for mo, mn in zip(p[2], q[2]):
                    do, dn = disp_of(mo), disp_of(mn)
                    if do is None or dn is None or do < 0x10:
                        continue
                    moved[do][dn] += 1
                    if do in want:
                        sites[do].append((p[0], q[0], p[3], q[3]))

    out = open(a.out, "w", encoding="utf-8") if a.out else sys.stdout
    print("%d changed function pairs compared" % len(pairs), file=out)
    for do in sorted(moved):
        c = moved[do]
        if set(c) == {do}:
            continue
        if sum(n for d, n in c.items() if d != do) < a.min:
            continue
        print("%6X -> %s" % (do, ", ".join(
            ("=%X x%d" if d == do else "%X x%d") % (d, n) for d, n in c.most_common())), file=out)
    for no in sorted(numbers):
        c = numbers[no]
        if set(c) != {no} and no < 0x10000:
            print("number %X -> %s" % (no, ", ".join(
                ("=%X x%d" if d == no else "%X x%d") % (d, n) for d, n in c.most_common())), file=out)
    for do in sorted(sites):
        print("\n== %X" % do, file=out)
        for s in sites[do]:
            print("  %8X -> %8X   %-45s %s" % s, file=out)


if __name__ == "__main__":
    main()
