# Reverse engineering Darkest.exe

The mod reaches into the game by address, so everything it touches was found in this build of
`Darkest.exe`, and the comment next to each address in the source says how it was found. Read those
before re-deriving anything.

## Rules

- **Never trust leaked function names.** Names that leak through lambda RTTI or an old symbol table
  come from a *different build*. Find functions by **string anchors** (an assert or log string the
  function uses), **RTTI class names** and vtables, or cross-references in *this* build — then verify.
- **Only write a value the engine would write itself, at a point the engine would write it.** Prefer
  calling the engine's own function (e.g. `Inventory::SetItemAtSlotIndex` for an item move) over
  poking fields. Several crashes came from doing otherwise.
- **Prove an instrument fires before believing its silence.**
- One stack sample of a render loop proves nothing; compare several.

## Toolchain (not in the repo)

Ghidra 12 + a JDK, x64dbg, ReClass.NET — see `third_party/TOOLS.md` for versions and download URLs.

- `scripts\ghidra\Analyze-Ghidra.ps1` — headless analysis of `Darkest.exe` into a Ghidra project
  (once, ~35 min).
- `scripts\ghidra\Run-GhidraScript.ps1 <script> -Args <args>` — run one of `scripts/ghidra/*.java`
  against it (seconds), e.g. `DecompileAt.java -Args 1405DF8F0`, `FindXrefs.java`, `ListStringRefs.java`.
- `tools/disasm.py <exe> <rva> [count]` — quick disassembly (capstone) with rip-relative targets resolved.
- `tools/find_xrefs.py`, `tools/rip_refs.py`, `tools/rtti_map.py`, `tools/dump_strings.py` — offline
  analysis without Ghidra.

## A game update

Steam patches move code and sometimes struct fields. The port procedure: `tools/port_bytes.py`
re-finds every address the source uses by byte signature in the new executable, `tools/field_shift.py`
checks struct offsets, `tools/remap_offsets.py` rewrites the constants. Verify with the quick tests.
