# Building

## Requirements

- Windows 10/11 x64.
- **Visual Studio 2022 Build Tools** (MSVC x64, Windows SDK). `Build.ps1` finds them with
  `vswhere`; the full IDE is not needed.
- Darkest Dungeon (Steam) to run it. Python 3.11+ for the tools (standard library only, plus
  `capstone` for the disassembly helpers).

Everything the build compiles or links against is in `third_party/` (Dear ImGui, MinHook, SDL2
headers and `SDL2.lib`, stb_image).

## Build

```powershell
.\Build.ps1 -Config Release            # a RELEASE build: build\dbghelp.dll
.\Build.ps1 -Config Release -Dev       # a DEVELOPER build (see below)
.\Build.ps1 -Config Release -Dev -Install   # ...and copy it into every test install
```

`-Install` copies `build\dbghelp.dll` and merges `DDCoop\ddcoop.ini` into `_windows\win64` of each
install it finds (`-GameDir`, `-P2Dir`, `-P3Dir`, `-P4Dir`; defaults are the developer's Steam
library). New ini keys are merged in; existing values are kept. A running game locks the DLL — close
the games first, or the install silently keeps the old one.

## Developer build vs release build

`DDCoop/src/ini_gate.h` decides which settings the DLL listens to:

- **Release** (default): every `[diag]`, `[experiment]` and `[probe]` setting is ignored, whatever a
  player's ini says. Only player settings (`[coop]`, `[net]`, `[log]` ...) are read.
- **`-Dev`**: every setting is read. The test harness depends on this — test switches such as
  `[diag] test_monster_pick=1` make a game do something by itself so a test needs no clicks.

`tools/make_release.py` refuses to package a `-Dev` build.

## Install by hand

Copy `build\dbghelp.dll` and an ini next to `Darkest.exe`
(`<Steam>\steamapps\common\DarkestDungeon\_windows\win64`). Remove `dbghelp.dll` to uninstall.
