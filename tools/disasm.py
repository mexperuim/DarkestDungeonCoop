r"""Disassemble a range of Darkest.exe by rva:  python toolsdisasm.py <exe> <rva> [count] [--grep text]
Prints rva, bytes and instruction; rip-relative operands are resolved to rvas (=> X)."""
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from port_bytes import Image  # noqa: E402


def main():
    img = Image(sys.argv[1])
    rva = int(sys.argv[2], 16)
    n = int(sys.argv[3]) if len(sys.argv) > 3 and not sys.argv[3].startswith("--") else 40
    g = sys.argv[sys.argv.index("--grep") + 1] if "--grep" in sys.argv else None
    f = img.func_of(rva)
    end = f[1] if (f and g) else rva + n * 15
    k = 0
    for ins in img.insns(rva, end):
        s = "%s %s" % (ins.mnemonic, ins.op_str)
        m = re.search(r"\[rip ([+-]) (0x[0-9a-f]+)\]", ins.op_str)
        if m:
            d = int(m.group(2), 16) * (1 if m.group(1) == "+" else -1)
            s += "   => %X" % (ins.address + ins.size + d)
        if g is None or g in s:
            print("%8X  %s" % (ins.address, s))
            k += 1
        if g is None and k >= n:
            break


if __name__ == "__main__":
    main()
