"""Find code that touches a given struct field offset, and name the function.

Ghidra's xrefs cannot help here: `Battle+0x1d3` is a displacement inside an
instruction, not an address, so nothing references it. But the displacement is
encoded literally in the instruction stream, so we can scan .text for it,
classify the opcode as a read or a write, and attribute each hit to a function
using the symbol map harvested from lambda RTTI.

    python find_field_access.py 0x338      # who reads Darkest+0x338 (autobattle)
    python find_field_access.py 0x880 --map ..\\reference\\symbol_map.tsv
"""

import argparse
import bisect
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from pe_probe import PE  # noqa: E402

DEFAULT_EXE = r"C:\Games\steamapps\common\DarkestDungeon\_windows\win64\Darkest.exe"
DEFAULT_MAP = r"C:\Games\steamapps\common\DarkestDungeon\_CoopModDev\research\symbol_map_current.tsv"

# Opcodes that take a modrm with a disp32, operating on a byte-sized field.
# Keyed by the opcode byte immediately preceding the modrm.
BYTE_OPS = {
    0xC6: ("write", "mov byte [reg+off], imm8"),
    0x88: ("write", "mov byte [reg+off], r8"),
    0x8A: ("read",  "mov r8, byte [reg+off]"),
    0x80: ("rmw",   "alu byte [reg+off], imm8 (cmp/and/or/...)"),
    0x38: ("read",  "cmp byte [reg+off], r8"),
    0x3A: ("read",  "cmp r8, byte [reg+off]"),
    0x84: ("read",  "test byte [reg+off], r8"),
}

# Same modrm shape, but REX.W-prefixed and operating on a full 64-bit slot.
# Pointer fields (Actor+0x880 holds an ActorCombatSkill*) live here, not in
# BYTE_OPS - missing these makes a pointer field look untouched.
QWORD_OPS = {
    0x89: ("write", "mov qword [reg+off], r64"),
    0x8B: ("read",  "mov r64, qword [reg+off]"),
    0x39: ("read",  "cmp qword [reg+off], r64"),
    0x3B: ("read",  "cmp r64, qword [reg+off]"),
    0x85: ("read",  "test qword [reg+off], r64"),
    0xC7: ("write", "mov qword [reg+off], imm32"),
}

REGS = ["rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi"]


def load_symbols(path):
    """Return (sorted_starts, [(start, size, name)])."""
    rows = []
    if not os.path.isfile(path):
        return [], []
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        next(f, None)
        for line in f:
            parts = line.rstrip("\n").split("\t")
            if len(parts) < 3:
                continue
            try:
                start = int(parts[0], 16)
                size = int(parts[1])
            except ValueError:
                continue
            rows.append((start, size, parts[2]))
    rows.sort()
    return [r[0] for r in rows], rows


def attribute(va, starts, rows):
    i = bisect.bisect_right(starts, va) - 1
    if i < 0:
        return None
    start, size, name = rows[i]
    return name if start <= va < start + size else None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("offset", help="struct field offset, e.g. 0x1d3")
    ap.add_argument("--exe", default=DEFAULT_EXE)
    ap.add_argument("--map", dest="symmap", default=DEFAULT_MAP)
    args = ap.parse_args()

    offset = int(args.offset, 0)
    if offset < 0x80:
        print("note: small offsets are usually encoded as disp8, not disp32;\n"
              "      this scanner only finds the disp32 form.")
    needle = struct.pack("<I", offset)

    pe = PE(args.exe)
    starts, rows = load_symbols(args.symmap)
    print(f"{pe.path}")
    print(f"searching .text for disp32 0x{offset:X}  "
          f"({len(rows)} named functions in map)\n")

    text = next((s for s in pe.sections if s["name"] == ".text"), None)
    if text is None:
        print("no .text section")
        return 1

    body = pe.data[text["raddr"]: text["raddr"] + text["rsize"]]
    hits, shown = 0, 0
    pos = 0
    while True:
        pos = body.find(needle, pos)
        if pos < 0:
            break
        # modrm sits immediately before the disp32; opcode before that
        # (possibly with a REX prefix before the opcode).
        modrm_off = pos - 1
        if modrm_off < 1:
            pos += 1
            continue
        modrm = body[modrm_off]
        op = body[modrm_off - 1]

        # mod=10 (disp32). Byte ops are bare; qword ops carry a REX.W prefix.
        rex_prev = body[modrm_off - 2] if modrm_off >= 2 else 0
        is_rexw = 0x48 <= rex_prev <= 0x4F and (rex_prev & 0x08)

        table = QWORD_OPS if (is_rexw and op in QWORD_OPS) else BYTE_OPS
        if (modrm & 0xC0) == 0x80 and op in table:
            kind, desc = table[op]
            rm = modrm & 0x07
            reg = REGS[rm] if rm != 4 else "sib"
            va = pe.image_base + text["vaddr"] + modrm_off - 1
            rex = body[modrm_off - 2] if modrm_off >= 2 else 0
            if 0x40 <= rex <= 0x4F:
                va -= 1
            name = attribute(va, starts, rows) or "<unnamed>"
            imm = ""
            if op in (0xC6, 0x80):
                imm_off = pos + 4
                if imm_off < len(body):
                    imm = f" imm=0x{body[imm_off]:02X}"
            print(f"  {kind:<5} {va:012X}  [{reg}+0x{offset:X}]{imm:<11} {desc}")
            print(f"        in: {name}")
            shown += 1
        hits += 1
        pos += 1

    print(f"\n{hits} raw disp32 matches, {shown} classified as byte field access")
    return 0


if __name__ == "__main__":
    sys.exit(main())
