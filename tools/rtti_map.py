#!/usr/bin/env python3
"""
rtti_map.py -- recover the C++ class layout of Darkest.exe from MSVC RTTI.

Darkest.exe is an unpacked x64 MSVC binary that ships full RTTI (no PDB, no
exports). That is enough to recover, for every polymorphic class:

    * its demangled name and namespace
    * its base-class list (from the RTTIClassHierarchyDescriptor)
    * the RVA of every vtable it owns (primary + multiple-inheritance subobjects)
    * the RVA of every virtual function in those vtables

That map is the backbone for hooking: instead of pattern-scanning for a
function body, we look up e.g. Battle::GameControlMessageProcessor's vtable and
hook slot N.

Outputs (into ../research/):
    rtti_classes.json   full machine-readable map
    rtti_classes.md     human-readable index
    vtable_index.csv    class,vtable_rva,slot_count  (quick lookup)

Usage:  python rtti_map.py [path\\to\\Darkest.exe]
"""

import csv
import json
import os
import re
import struct
import sys
from collections import defaultdict
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rig  # noqa: E402  (where the game installs are)

DEFAULT_EXE = rig.EXE
OUT_DIR = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "research")


class PE:
    def __init__(self, path):
        self.path = path
        self.data = open(path, "rb").read()
        d = self.data
        e = struct.unpack_from("<I", d, 0x3C)[0]
        if d[e:e + 4] != b"PE\0\0":
            raise ValueError("not a PE")
        self.nsec = struct.unpack_from("<H", d, e + 6)[0]
        opt = e + 24
        self.image_base = struct.unpack_from("<Q", d, opt + 24)[0]
        opt_size = struct.unpack_from("<H", d, e + 20)[0]
        ndirs = struct.unpack_from("<I", d, opt + 108)[0]
        self.dirs = [struct.unpack_from("<II", d, opt + 112 + 8 * i) for i in range(ndirs)]
        self.sections = []
        so = opt + opt_size
        for i in range(self.nsec):
            o = so + 40 * i
            name = d[o:o + 8].rstrip(b"\0").decode("ascii", "replace")
            vsize, va, rsize, raw = struct.unpack_from("<IIII", d, o + 8)
            self.sections.append((name, va, vsize, raw, rsize))

    def sec(self, name):
        for s in self.sections:
            if s[0] == name:
                return s
        return None

    def rva_to_off(self, rva):
        for name, va, vsize, raw, rsize in self.sections:
            if va <= rva < va + max(vsize, rsize):
                off = raw + (rva - va)
                if off < len(self.data):
                    return off
        return None

    def off_to_rva(self, off):
        for name, va, vsize, raw, rsize in self.sections:
            if raw <= off < raw + rsize:
                return va + (off - raw)
        return None

    def u32(self, off):
        return struct.unpack_from("<I", self.data, off)[0]

    def u64(self, off):
        return struct.unpack_from("<Q", self.data, off)[0]


def demangle(mangled):
    """Turn '.?AVGameControlMessageProcessor@Battle@@' into 'Battle::GameControlMessageProcessor'."""
    m = mangled
    kind = "class"
    if m.startswith(".?AV"):
        m = m[4:]
    elif m.startswith(".?AU"):
        kind = "struct"
        m = m[4:]
    else:
        return mangled, kind
    m = m.rstrip("@")
    parts = [p for p in m.split("@") if p]
    return "::".join(reversed(parts)), kind


def main():
    exe = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_EXE
    pe = PE(exe)
    d = pe.data
    print("[*] %s  (%.1f MB, image base %#x)" % (exe, len(d) / 1e6, pe.image_base))

    # ---- 1. type descriptors -------------------------------------------------
    # TypeDescriptor { void* vfptr; void* spare; char name[]; }
    # so the descriptor RVA is (rva of its name string) - 16 on x64.
    td_by_rva = {}
    for m in re.finditer(rb"\.\?A[VU][A-Za-z0-9_@?$<>\-]{2,220}\x00", d):
        name_off = m.start()
        name_rva = pe.off_to_rva(name_off)
        if name_rva is None:
            continue
        td_rva = name_rva - 16
        mangled = m.group()[:-1].decode("ascii", "replace")
        td_by_rva[td_rva] = mangled
    print("[*] type descriptors: %d" % len(td_by_rva))

    # ---- 2. complete object locators ----------------------------------------
    # x64 RTTICompleteObjectLocator {
    #   u32 signature(=1); u32 offset; u32 cdOffset;
    #   u32 pTypeDescriptor(RVA); u32 pClassDescriptor(RVA); u32 pSelf(RVA); }
    cols = {}
    for sec_name in (".rdata", ".data"):
        s = pe.sec(sec_name)
        if not s:
            continue
        _, va, vsize, raw, rsize = s
        end = raw + rsize
        for off in range(raw, end - 24, 4):
            if pe.u32(off) != 1:
                continue
            td_rva = pe.u32(off + 12)
            if td_rva not in td_by_rva:
                continue
            self_rva = pe.u32(off + 20)
            col_rva = pe.off_to_rva(off)
            if self_rva != col_rva:
                continue
            cols[col_rva] = {
                "offset": pe.u32(off + 4),
                "cd_offset": pe.u32(off + 8),
                "td_rva": td_rva,
                "chd_rva": pe.u32(off + 16),
            }
    print("[*] complete object locators: %d" % len(cols))

    # ---- 3. class hierarchy descriptors -> base class names ------------------
    def bases_of(chd_rva):
        off = pe.rva_to_off(chd_rva)
        if off is None:
            return []
        try:
            num, arr_rva = pe.u32(off + 8), pe.u32(off + 12)
        except struct.error:
            return []
        if num > 200:
            return []
        aoff = pe.rva_to_off(arr_rva)
        if aoff is None:
            return []
        out = []
        for i in range(num):
            try:
                bcd_rva = pe.u32(aoff + 4 * i)
            except struct.error:
                break
            boff = pe.rva_to_off(bcd_rva)
            if boff is None:
                continue
            btd = pe.u32(boff)
            if btd in td_by_rva:
                out.append(demangle(td_by_rva[btd])[0])
        return out

    # ---- 4. vtables: an 8-byte pointer to a COL, followed by the slots -------
    # scan .rdata for qwords equal to image_base + col_rva
    col_addrs = {pe.image_base + r: r for r in cols}
    text = pe.sec(".text")
    text_lo, text_hi = text[1], text[1] + max(text[2], text[4])

    vtables = defaultdict(list)  # col_rva -> [ (vtable_rva, [slot rvas]) ]
    for sec_name in (".rdata", ".data"):
        s = pe.sec(sec_name)
        if not s:
            continue
        _, va, vsize, raw, rsize = s
        end = raw + rsize
        off = raw
        while off < end - 8:
            q = pe.u64(off)
            if q in col_addrs:
                vt_off = off + 8
                slots = []
                p = vt_off
                while p < end - 8:
                    fn = pe.u64(p)
                    if fn == 0:
                        break
                    rva = fn - pe.image_base
                    if not (text_lo <= rva < text_hi):
                        break
                    slots.append(rva)
                    p += 8
                if slots:
                    vtables[col_addrs[q]].append((pe.off_to_rva(vt_off), slots))
                off = p
                continue
            off += 8
    print("[*] vtables located: %d" % sum(len(v) for v in vtables.values()))

    # ---- 5. assemble --------------------------------------------------------
    classes = {}
    for col_rva, col in cols.items():
        mangled = td_by_rva[col["td_rva"]]
        name, kind = demangle(mangled)
        rec = classes.setdefault(name, {
            "name": name,
            "kind": kind,
            "mangled": mangled,
            "bases": [],
            "vtables": [],
        })
        b = bases_of(col["chd_rva"])
        if len(b) > len(rec["bases"]):
            rec["bases"] = b
        for vt_rva, slots in vtables.get(col_rva, []):
            rec["vtables"].append({
                "vtable_rva": vt_rva,
                "this_offset": col["offset"],
                "slots": slots,
            })

    os.makedirs(OUT_DIR, exist_ok=True)
    jpath = os.path.join(OUT_DIR, "rtti_classes.json")
    with open(jpath, "w", encoding="utf-8") as f:
        json.dump({
            "exe": exe,
            "image_base": pe.image_base,
            "classes": classes,
        }, f, indent=1)

    csvpath = os.path.join(OUT_DIR, "vtable_index.csv")
    with open(csvpath, "w", newline="", encoding="utf-8") as f:
        w = csv.writer(f)
        w.writerow(["class", "vtable_rva", "this_offset", "slots", "first_slot_rva"])
        for name in sorted(classes):
            for vt in classes[name]["vtables"]:
                w.writerow([name, "0x%X" % vt["vtable_rva"], vt["this_offset"],
                            len(vt["slots"]), "0x%X" % vt["slots"][0]])

    # markdown index, grouped by top-level namespace
    by_ns = defaultdict(list)
    for name, rec in classes.items():
        ns = name.split("::")[0] if "::" in name else "(global)"
        by_ns[ns].append(rec)
    mdpath = os.path.join(OUT_DIR, "rtti_classes.md")
    with open(mdpath, "w", encoding="utf-8") as f:
        f.write("# Darkest.exe RTTI class map\n\n")
        f.write("Generated by `tools/rtti_map.py`. Image base `%#x`; "
                "RVAs are file-relative, add the runtime module base.\n\n" % pe.image_base)
        f.write("%d polymorphic classes, %d vtables.\n\n"
                % (len(classes), sum(len(c["vtables"]) for c in classes.values())))
        for ns in sorted(by_ns, key=lambda s: (-len(by_ns[s]), s)):
            f.write("## %s (%d)\n\n" % (ns, len(by_ns[ns])))
            for rec in sorted(by_ns[ns], key=lambda r: r["name"]):
                vts = ", ".join("`0x%X`(%d slots)" % (v["vtable_rva"], len(v["slots"]))
                                for v in rec["vtables"]) or "_no vtable found_"
                f.write("- **%s** — vtable %s\n" % (rec["name"], vts))
                if rec["bases"][1:]:
                    f.write("  - bases: %s\n" % ", ".join(rec["bases"][1:]))
            f.write("\n")

    print("[+] wrote %s" % jpath)
    print("[+] wrote %s" % mdpath)
    print("[+] wrote %s" % csvpath)
    print("[*] %d classes, %d vtables"
          % (len(classes), sum(len(c["vtables"]) for c in classes.values())))


if __name__ == "__main__":
    main()
