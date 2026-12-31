# tools

Python 3 (standard library; `capstone` for the disassembly helpers) and a few PowerShell scripts.
Run from the repository root, e.g. `python tools\qt.py --list`.

## The rig

| Tool | |
| --- | --- |
| `setup_rig.py` | set up or check a developer rig: clones, developer build, seats, save points ([docs/DEV-RIG.md](../docs/DEV-RIG.md)) |
| `rig.py` | where the game installs are (`DD_STEAM_COMMON`, else Steam's library list); every tool imports it |
| `Link-P2Install.ps1` | make a test install as a hardlink clone of the game (a few MB instead of 3.6 GB) |

## Testing

| Tool | |
| --- | --- |
| `qt.py` | **quick tests** — short single-goal tests fired back to back ([docs/TESTING.md](../docs/TESTING.md)) |
| `coop.py` | launch / drive / kill test sessions (`session --three --teams HHM [--seed <save point>] [--hand]`) |
| `cove_walk.py` | a session, then the walk to the first Cove fight |
| `cove_full.py` | a whole Cove expedition, automatic |
| `regress.py` | the long scenario battery (whole expeditions) |
| `hand_test.py`, `manual3.py` | windows for a hand test, nothing automated |
| `check_fight.py` | did one fight play out the same on both games |
| `check_run.py` | a whole session's consistency |
| `draw_align.py`, `turn_draws.py` | line up the engine's dice draws of host and guest for one fight / turn |
| `shot.py` | a picture of a running game's own frame |
| `ini_set.py` | set one ini key, leaving the rest of the file alone |
| `front_window.ps1` | bring a test window to the front |
| `steam_bridge.py`, `steam_gs.py`, `steam_self.py` | Steam P2P bridge experiments and self-tests |

## CI checks

| Tool | |
| --- | --- |
| `check_release_files.py` | no developer setting can reach a release (shipped ini, its template, the release DLL) |
| `check_hardening.py` | the built DLL has ASLR, DEP and stack cookies (Control Flow Guard reported) |

## Debugging

| Tool | |
| --- | --- |
| `hang_stack.py` | where a live game's main thread is (several samples: a moving RIP is waiting, not frozen) |
| `dump_stack.py` | the probable stack in one of the mod's crash dumps |
| `map_rva.py` | name the mod function holding an address in `dbghelp.dll` (from the build's map file) |
| `dsave.py` | decode a binary Darkest Dungeon save into a readable tree |
| `cove_map.py` | a dungeon's room graph from a save's `persist.map.json` |

## Reverse engineering `Darkest.exe`

| Tool | |
| --- | --- |
| `disasm.py` | disassemble by rva, rip-relative targets resolved |
| `find_xrefs.py`, `rip_refs.py` | which code references a string / an address |
| `find_field_access.py`, `find_dword_field.py` | which code touches a struct field |
| `rtti_map.py` | C++ class layout from MSVC RTTI |
| `leak_names.py`, `ghidra_apply_leaked_names.py` | names leaked through lambda RTTI (another build: verify before use) |
| `dump_strings.py`, `neighbours.py`, `imports.py`, `entropy_scan.py`, `pe_probe.py` | strings, imports, PE structure |

## Porting to a game update

| Tool | |
| --- | --- |
| `update_game.py` | **start here**: all of it in one command (docs/GAME-UPDATE.md) |
| `port_bytes.py` | re-find every engine address the mod uses in a new build, by byte signature |
| `remap_offsets.py` | rewrite the mod's address constants for the new build |
| `func_diff.py`, `pair_insn.py` | what changed in a function; where an instruction went |
| `field_shift.py`, `offset_diff.py` | did struct fields move |

## Checking the source

| Tool | |
| --- | --- |
| `check_source.py` | the rules the build enforces: addresses in one file, protocol number, the file table |
| `same_code.py` | did a refactor change the built DLL? |

## Releasing

| Tool | |
| --- | --- |
| `make_release.py` | the only way to package a release ([docs/RELEASING.md](../docs/RELEASING.md)) |
