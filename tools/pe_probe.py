"""Minimal PE reader for the Darkest Dungeon co-op work.

No third-party deps - parses just enough of the PE format to answer the
questions we actually have: what does the binary import, where are its
sections, and does a given symbol survive in a particular build variant.
"""

import struct
import sys
import hashlib


class PE:
    def __init__(self, path):
        self.path = path
        with open(path, "rb") as f:
            self.data = f.read()
        d = self.data
        if d[:2] != b"MZ":
            raise ValueError(f"{path}: not a PE (no MZ)")
        self.pe_off = struct.unpack_from("<I", d, 0x3C)[0]
        if d[self.pe_off:self.pe_off + 4] != b"PE\0\0":
            raise ValueError(f"{path}: bad PE signature")

        coff = self.pe_off + 4
        (self.machine, self.n_sections, self.timestamp,
         _sym, _nsym, self.opt_size, self.characteristics) = struct.unpack_from("<HHIIIHH", d, coff)

        self.opt_off = coff + 20
        self.magic = struct.unpack_from("<H", d, self.opt_off)[0]
        self.is64 = self.magic == 0x20B
        self.image_base = struct.unpack_from("<Q" if self.is64 else "<I", d,
                                             self.opt_off + (24 if self.is64 else 28))[0]

        # Data directories start after the fixed part of the optional header.
        dd_off = self.opt_off + (112 if self.is64 else 96)
        self.n_dirs = struct.unpack_from("<I", d, self.opt_off + (108 if self.is64 else 92))[0]
        self.dirs = [struct.unpack_from("<II", d, dd_off + i * 8) for i in range(self.n_dirs)]

        self.sections = []
        sec_off = self.opt_off + self.opt_size
        for i in range(self.n_sections):
            o = sec_off + i * 40
            name = d[o:o + 8].rstrip(b"\0").decode("latin1")
            vsize, vaddr, rsize, raddr = struct.unpack_from("<IIII", d, o + 8)
            chars = struct.unpack_from("<I", d, o + 36)[0]
            self.sections.append(dict(name=name, vsize=vsize, vaddr=vaddr,
                                      rsize=rsize, raddr=raddr, chars=chars))

    def rva_to_off(self, rva):
        for s in self.sections:
            if s["vaddr"] <= rva < s["vaddr"] + max(s["vsize"], s["rsize"]):
                delta = rva - s["vaddr"]
                if delta < s["rsize"]:
                    return s["raddr"] + delta
        return None

    def cstr(self, off):
        end = self.data.index(b"\0", off)
        return self.data[off:end].decode("latin1")

    def imports(self):
        """Yield (dll_name, [symbols]) from the import directory."""
        if len(self.dirs) < 2:
            return
        rva, size = self.dirs[1]
        if not rva:
            return
        off = self.rva_to_off(rva)
        if off is None:
            return
        i = 0
        while True:
            ent = self.data[off + i * 20: off + (i + 1) * 20]
            if len(ent) < 20 or ent == b"\0" * 20:
                break
            olt, _ts, _fc, name_rva, iat = struct.unpack("<IIIII", ent)
            name_off = self.rva_to_off(name_rva)
            if name_off is None:
                break
            dll = self.cstr(name_off)
            syms = []
            thunk_rva = olt or iat
            t_off = self.rva_to_off(thunk_rva)
            if t_off is not None:
                step = 8 if self.is64 else 4
                fmt = "<Q" if self.is64 else "<I"
                ord_flag = (1 << 63) if self.is64 else (1 << 31)
                j = 0
                while True:
                    val = struct.unpack_from(fmt, self.data, t_off + j * step)[0]
                    if val == 0:
                        break
                    if val & ord_flag:
                        syms.append(f"#{val & 0xFFFF}")
                    else:
                        n_off = self.rva_to_off(val & 0x7FFFFFFF)
                        if n_off is not None:
                            syms.append(self.cstr(n_off + 2))
                    j += 1
            yield dll, syms
            i += 1

    def sha256(self):
        return hashlib.sha256(self.data).hexdigest()

    def has(self, needle):
        return needle.encode("latin1") in self.data


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        print("usage: pe_probe.py <exe> [--imports] [--sections] [--has STR ...]")
        return 1

    pe = PE(sys.argv[1])
    args = sys.argv[2:]

    print(f"{pe.path}")
    print(f"  machine   0x{pe.machine:04X}  ({'x64' if pe.is64 else 'x86'})")
    print(f"  timestamp 0x{pe.timestamp:08X}")
    print(f"  imagebase 0x{pe.image_base:X}")
    print(f"  sha256    {pe.sha256()}")

    if "--sections" in args:
        print("  sections:")
        for s in pe.sections:
            print(f"    {s['name']:<8} rva=0x{s['vaddr']:<8X} vsize={s['vsize']:>11,} "
                  f"raw={s['rsize']:>11,} chars=0x{s['chars']:08X}")

    if "--imports" in args:
        print("  imports:")
        for dll, syms in pe.imports():
            print(f"    {dll}  ({len(syms)} symbols)")
            if "--verbose" in args:
                for s in syms:
                    print(f"        {s}")

    if "--has" in args:
        needles = args[args.index("--has") + 1:]
        print("  symbol presence:")
        for n in needles:
            if n.startswith("--"):
                continue
            print(f"    {'YES' if pe.has(n) else ' no'}  {n}")

    return 0


if __name__ == "__main__":
    sys.exit(main())
