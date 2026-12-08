"""Name the mod function that holds an rva of dbghelp.dll (the mod), from the
linker map the build writes (build\\dbghelp.map). Use it on the dbghelp.dll+0x...
lines tools\\dump_stack.py prints. The map must be from the same build as the dump.

    python tools\\map_rva.py 0x40FB9 0x21652 ...
"""
import os
import re
import sys


def main(argv):
    here = os.path.dirname(os.path.abspath(__file__))
    mp = os.path.join(here, "..", "build", "dbghelp.map")
    base = None
    syms = []
    for line in open(mp, encoding="latin-1"):
        m = re.search(r"Preferred load address is ([0-9a-fA-F]+)", line)
        if m:
            base = int(m.group(1), 16)
        m = re.match(r"\s*[0-9a-fA-F]{4}:[0-9a-fA-F]{8}\s+(\S+)\s+([0-9a-fA-F]{16})\s", line)
        if m and base is not None:
            syms.append((int(m.group(2), 16) - base, m.group(1)))
    syms.sort()
    for a in argv[1:]:
        rva = int(a, 16)
        best = None
        for s_rva, name in syms:
            if s_rva <= rva:
                best = (s_rva, name)
            else:
                break
        print("0x%X  %s+0x%X" % (rva, best[1], rva - best[0]) if best else "0x%X  ?" % rva)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
