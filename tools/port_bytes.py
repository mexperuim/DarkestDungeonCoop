"""Remap the mod's engine addresses to a new game build, from the two exes alone.

    python tools\\port_bytes.py <old.exe> <new.exe> [-o map_new.txt]

Same idea as ExportSignatures.java + MatchSignatures.java, but in one process with
capstone instead of a 25-minute Ghidra analysis and two headless round-trips: a
function's instructions with their operands masked out (no call targets, no RIP
displacements, no immediates) are the same bytes in the next build unless the
function itself was edited. Function boundaries come from .pdata (the x64
exception directory), which the compiler writes and which needs no analysis.

Code addresses are matched through their enclosing function, then the offset
inside the function is carried over (only trusted when the whole function
matched). Data addresses are matched through the instructions that reference
them: the referencing function is matched as code, the same instruction is read
in the new build, and its displacement gives the new address. Every usable
reference must agree.

Output is MatchSignatures.java's format, so tools\\remap_offsets.py consumes it:
    <oldRva> <newRva> <kind> <how> <note>
Exit code is non-zero if anything is unresolved or needs a human look.

WRITTEN 2026-09-23 for the 6AA18626 -> 6AB13309 update (see NEXT-SESSION.md).
"""
import argparse
import bisect
import os
import re
import struct
import sys
from collections import defaultdict, Counter

import capstone

SRC = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "DDCoop", "src")
HEX = re.compile(r"0x([0-9A-Fa-f]{5,8})(u?)\b")
WINDOW = 0x40000          # how far a function may have moved
PREFIX_INSTS = 24         # unique-prefix fallback, as in MatchSignatures.java
NEAR_REF = 0x200          # a data rva may be a field this far past a referenced address


def scan_sources():
    """Every in-range hex literal in the mod sources: rva -> [(file, line)]."""
    where = defaultdict(list)
    for name in sorted(os.listdir(SRC)):
        if not name.endswith((".cpp", ".h")):
            continue
        with open(os.path.join(SRC, name), encoding="utf-8", errors="replace") as f:
            for no, text in enumerate(f, 1):
                for m in HEX.finditer(text):
                    v = int(m.group(1), 16)
                    if 0x100000 <= v < 0x3000000:
                        where[v].append((name, no))
    return where


class Image:
    def __init__(self, path):
        self.path = path
        self.d = open(path, "rb").read()
        e = struct.unpack_from("<I", self.d, 0x3C)[0]
        nsec = struct.unpack_from("<H", self.d, e + 6)[0]
        optsz = struct.unpack_from("<H", self.d, e + 20)[0]
        opt = e + 24
        self.stamp = struct.unpack_from("<I", self.d, e + 8)[0]
        self.base = struct.unpack_from("<Q", self.d, opt + 24)[0]
        self.image_size = struct.unpack_from("<I", self.d, opt + 56)[0]
        self.sections = []
        for i in range(nsec):
            o = opt + optsz + i * 40
            name = self.d[o:o + 8].rstrip(b"\0").decode("latin1")
            vsz, va, rsz, ra = struct.unpack_from("<IIII", self.d, o + 8)
            chars = struct.unpack_from("<I", self.d, o + 36)[0]
            self.sections.append(dict(n=name, va=va, vsz=vsz, ra=ra, rsz=rsz,
                                      exec=bool(chars & 0x20000000)))
        # data directory 3 = exception table: RUNTIME_FUNCTION {Begin, End, UnwindInfo}
        pd_rva, pd_sz = struct.unpack_from("<II", self.d, opt + 112 + 3 * 8)
        off = self.rva_to_off(pd_rva)
        funcs = set()
        for i in range(pd_sz // 12):
            b, en, _ = struct.unpack_from("<III", self.d, off + i * 12)
            if b and en > b:
                funcs.add((b, en))
        self.funcs = sorted(funcs)
        self.fstarts = [f[0] for f in self.funcs]
        self.md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
        self.md.detail = True
        self._sig = {}

    def sec_of(self, rva):
        for s in self.sections:
            if s["va"] <= rva < s["va"] + max(s["vsz"], s["rsz"]):
                return s
        return None

    def rva_to_off(self, rva):
        s = self.sec_of(rva)
        if not s:
            return None
        o = s["ra"] + (rva - s["va"])
        return o if o < s["ra"] + s["rsz"] else None   # None: virtual tail (bss)

    def read(self, rva, n):
        o = self.rva_to_off(rva)
        return None if o is None else self.d[o:o + n]

    def func_of(self, rva):
        i = bisect.bisect_right(self.fstarts, rva) - 1
        while i >= 0:
            b, e = self.funcs[i]
            if b <= rva < e:
                return (b, e)
            if e <= rva and b < rva - 0x100000:
                break
            i -= 1
        return None

    def funcs_in(self, lo, hi):
        i = bisect.bisect_left(self.fstarts, lo)
        j = bisect.bisect_right(self.fstarts, hi)
        return self.funcs[i:j]

    def insns(self, begin, end):
        code = self.read(begin, end - begin)
        return [] if code is None else list(self.md.disasm(code, begin))

    def sig(self, begin, end, limit=None):
        """(masked bytes, [insn rva], [insn size]) of a function body."""
        key = (begin, end, limit)
        if key in self._sig:
            return self._sig[key]
        out, rvas, lens = bytearray(), [], []
        for ins in self.insns(begin, end):
            b = bytearray(ins.bytes)
            enc = ins.encoding
            for o, n in ((enc.disp_offset, enc.disp_size), (enc.imm_offset, enc.imm_size)):
                for k in range(o, min(o + n, len(b))) if n else ():
                    b[k] = 0
            out += b
            rvas.append(ins.address)
            lens.append(ins.size)
            if limit and len(rvas) >= limit:
                break
        res = (bytes(out), rvas, lens)
        self._sig[key] = res
        return res


def match_func(old, new, ob, oe, window=WINDOW):
    """Counterpart of old function (ob, oe) in `new`: ((nb, ne), how) or (None, why).
    `how` starts with 'full' when the whole function matched (offsets inside it carry
    over); 'prefix' means only the start matched."""
    olen = oe - ob
    obytes = old.read(ob, olen)
    cands = new.funcs_in(ob - window, ob + window)

    def pick(hits, how):
        if len(hits) == 1:
            return hits[0], how
        best = min(hits, key=lambda c: abs(c[0] - ob))
        return best, how + "-multi%d" % len(hits)

    hits = [c for c in cands if c[1] - c[0] == olen and new.read(c[0], olen) == obytes]
    if hits:
        return pick(hits, "full-bytes")

    osig = old.sig(ob, oe)[0]
    hits = [c for c in cands if c[1] - c[0] == olen and new.sig(*c)[0] == osig]
    if hits:
        return pick(hits, "full-masked")

    opre = old.sig(ob, oe, PREFIX_INSTS)[0]
    hits = [c for c in cands if new.sig(c[0], c[1], PREFIX_INSTS)[0] == opre]
    if hits:
        return pick(hits, "prefix%d" % PREFIX_INSTS)
    return None, "unmatched"


def build_refmap(img):
    """rva referenced by code -> [(insn rva, insn size, 'rip'|'abs')]."""
    refs = defaultdict(list)
    lo, hi = img.base, img.base + img.image_size
    for b, e in img.funcs:
        for ins in img.insns(b, e):
            enc = ins.encoding
            if enc.disp_size == 4 and "rip" in ins.op_str:
                disp = struct.unpack_from("<i", ins.bytes, enc.disp_offset)[0]
                refs[ins.address + ins.size + disp].append((ins.address, ins.size, "rip"))
            elif enc.imm_size == 8:
                imm = struct.unpack_from("<Q", ins.bytes, enc.imm_offset)[0]
                if lo <= imm < hi:
                    refs[imm - img.base].append((ins.address, ins.size, "abs"))
    return refs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("old")
    ap.add_argument("new")
    ap.add_argument("-o", "--out", default="map_new.txt")
    ap.add_argument("--only", help="a file with the addresses to carry over (hex, one per line), not the sources'")
    a = ap.parse_args()

    old, new = Image(a.old), Image(a.new)
    print("old %08X  %d funcs    new %08X  %d funcs" % (old.stamp, len(old.funcs),
                                                         new.stamp, len(new.funcs)))
    where = {int(x, 16): [] for x in open(a.only).read().split()} if a.only else scan_sources()
    # SizeOfImage literal in game_version.cpp is not an address
    where.pop(old.image_size, None)
    tgts = sorted(where)
    code_t = [t for t in tgts if (old.sec_of(t) or {}).get("exec")]
    data_t = [t for t in tgts if t not in code_t]
    print("targets: %d  (code %d, data %d)" % (len(tgts), len(code_t), len(data_t)))

    fn_map = {}
    report = []   # (old, new|None, kind, how, note, needs_look)

    def match_cached(ob, oe):
        if (ob, oe) not in fn_map:
            fn_map[(ob, oe)] = match_func(old, new, ob, oe)
        return fn_map[(ob, oe)]

    for t in code_t:
        f = old.func_of(t)
        if not f:
            report.append((t, None, "code", "no-pdata-function", "", True))
            continue
        nf, how = match_cached(*f)
        if nf is None:
            report.append((t, None, "code", how, "fn=%X" % f[0], True))
            continue
        inside = t - f[0]
        # an offset inside a function only carries over if the whole body matched
        look = inside != 0 and not how.startswith("full")
        look = look or "multi" in how
        report.append((t, nf[0] + inside, "code", how,
                       "fn=%X->%X +%X" % (f[0], nf[0], inside), look))

    print("indexing code references in the old build...")
    orefs = build_refmap(old)
    print("  %d referenced addresses" % len(orefs))

    for t in data_t:
        anchor = delta = None
        for dd in range(0, NEAR_REF + 1):
            if (t - dd) in orefs:
                anchor, delta = t - dd, dd
                break
        if anchor is None:
            report.append((t, None, "data", "no-code-reference", "", True))
            continue
        answers = Counter()
        via = []
        for irva, ilen, kind in orefs[anchor]:
            f = old.func_of(irva)
            if not f:
                continue
            nf, how = match_cached(*f)
            if nf is None or not how.startswith("full"):
                continue
            osig = old.sig(*f)
            nsig = new.sig(*nf)
            try:
                idx = osig[1].index(irva)
            except ValueError:
                continue
            if idx >= len(nsig[1]) or nsig[2][idx] != ilen:
                continue
            nrva = nsig[1][idx]
            ins = next(new.md.disasm(new.read(nrva, ilen), nrva), None)
            if ins is None:
                continue
            enc = ins.encoding
            if kind == "rip" and enc.disp_size == 4:
                disp = struct.unpack_from("<i", ins.bytes, enc.disp_offset)[0]
                answers[ins.address + ins.size + disp + delta] += 1
            elif kind == "abs" and enc.imm_size == 8:
                imm = struct.unpack_from("<Q", ins.bytes, enc.imm_offset)[0]
                answers[imm - new.base + delta] += 1
            else:
                continue
            via.append("%X" % irva)
        nrefs = len(orefs[anchor])
        if len(answers) == 1:
            nt = next(iter(answers))
            used = sum(answers.values())
            report.append((t, nt, "data", "refs%d/%d%s" % (used, nrefs, "+%X" % delta if delta else ""),
                           "via " + ",".join(via[:3]), used < 2 and nrefs >= 2))
        elif answers:
            report.append((t, None, "data", "conflict:" + ",".join("%X" % k for k in answers),
                           "", True))
        else:
            report.append((t, None, "data", "no-usable-reference", "refs=%d" % nrefs, True))

    report.sort(key=lambda r: r[0])
    with open(a.out, "w", encoding="utf-8") as w:
        for o, n, kind, how, note, look in report:
            w.write("%X %s %s %s %s%s\n" % (o, "%X" % n if n is not None else "?", kind, how, note, " LOOK" if look else ""))

    print("\n%8s %8s %8s %4s %-20s %s" % ("old", "new", "delta", "kind", "how", "source"))
    for o, n, kind, how, note, look in report:
        d = "" if n is None else "%+X" % (n - o)
        print("%8X %8s %8s %4s %-20s %s%s" % (o, "%X" % n if n is not None else "?", d, kind, how,
                                            where[o][:2], "   <-- LOOK" if look else ""))
    bad = [r for r in report if r[1] is None]
    look = [r for r in report if r[1] is not None and r[5]]
    hist = Counter(("%s %+X" % (r[2], r[1] - r[0])) for r in report if r[1] is not None)
    print("\nmatched %d / %d, unresolved %d, needs a look %d  ->  %s"
          % (len(report) - len(bad), len(report), len(bad), len(look), a.out))
    print("delta histogram:")
    for k, v in sorted(hist.items()):
        print("   %-16s %d" % (k, v))
    return 1 if (bad or look) else 0


if __name__ == "__main__":
    sys.exit(main())
