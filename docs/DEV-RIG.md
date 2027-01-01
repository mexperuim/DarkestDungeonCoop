# Setting up a developer rig

Multiplayer is developed and tested on **one PC**: several copies of the game run side by side and
play each other over the local network. This page sets that up from nothing.

## Quick start

```powershell
git clone <this repository>
cd DarkestDungeonCoop
python tools\setup_rig.py              # 3 installs: host + 2 guests (safe to rerun)
python tools\qt.py inv_host            # a first quick test: ~1 minute
```

`setup_rig.py` does every step below and reports what it found; `--check` only reports. The rest of
this page is what it does and why, for when something needs doing by hand.

## 1. What you need

| | |
| --- | --- |
| Windows 10/11 x64 | the game and the mod are Windows-only |
| Darkest Dungeon (Steam), current build | the mod checks the game build and switches itself off on any other |
| Visual Studio 2022 Build Tools | MSVC x64 + Windows SDK ([docs/BUILDING.md](BUILDING.md)) |
| Python 3.11+ | the harness uses the standard library; `pip install capstone` for the disassembly tools |
| ~10 GB free on the game's drive | for headroom only — the clones themselves cost a few MB each |
| 16 GB RAM recommended | each running game takes ~1 GB; a 3-player test runs three |

The Workshop mods you have enabled are fine — every install shares the same Workshop folder, so all
"players" on the rig always match.

## 2. Where the tools look for the game

Every tool and `Build.ps1` find the game the same way (`tools/rig.py`):

1. the **`DD_STEAM_COMMON`** environment variable — your `...\steamapps\common` folder;
2. otherwise Steam's own library list (the library that holds Darkest Dungeon);
3. otherwise, if this repository sits inside the game folder, that game;
4. otherwise `C:\Games\steamapps\common`.

`python tools\rig.py` prints what it found and every install's seat. If Steam has the game in an
unusual place, set it once:

```powershell
setx DD_STEAM_COMMON "D:\SteamLibrary\steamapps\common"
```

## 3. Test installs: hardlink clones

The rig is the real install plus clones next to it:

```
steamapps\common\DarkestDungeon      the real install (Steam keeps it updated) — only 4+ player tests use it
steamapps\common\DarkestDungeon2     clone — the HOST in tests
steamapps\common\DarkestDungeon3     clone — the second guest ("guest2", the Monsters player in 3-player tests)
steamapps\common\DarkestDungeon4     clone — the first guest ("guest")
steamapps\common\DarkestDungeon5..8  clones — players 5 to 8
```

A clone is not a copy: `tools\Link-P2Install.ps1 -Target <folder>` rebuilds the folder as
**hardlinks** into the real install — about 14,000 links, a few MB of metadata instead of 3.6 GB,
made in seconds. The files the game or the mod write at runtime (`app.log`, `ddcoop.ini`,
`dbghelp.dll`, the mod's logs) are real per-install files, so instances never write through each
other.

> **After every Steam update of the game, re-clone** (`python tools\setup_rig.py --relink`). Steam
> replaces files instead of writing through the links, so the clones silently keep the old build —
> which shows up as saves that won't load between instances, or desyncs with no visible cause.
> `setup_rig.py --check` flags a stale clone. Hardlinks need the clones on the same drive as the game.

Close every game before cloning; their files are locked while they run.

## 4. The mod in every install

```powershell
.\Build.ps1 -Config Release -Dev -Install
```

builds a **developer build** and copies `dbghelp.dll` into the real install and every clone it finds,
merging new keys of `DDCoop\ddcoop.ini` into each install's own `ddcoop.ini`. A developer build listens
to the `[diag]` test switches the harness depends on; a release build ignores them.

A running game locks its `dbghelp.dll`, and the install then keeps the old one — close the games
before installing.

The real install is often also the developer's own Steam game. `-ClonesOnly` leaves it out
(`.\Build.ps1 -Config Release -Dev -Install -ClonesOnly`); tests with up to three players need
nothing else. Put a release `dbghelp.dll` back in it when it should play with players on a release.

## 5. Seats

Each install's `_windows\win64\ddcoop.ini` says which seat it takes in automated tests:

| Install | `[coop] role` | `[coop] harness_seat` | harness name |
| --- | --- | --- | --- |
| `DarkestDungeon2` | `host` | — | host |
| `DarkestDungeon4` | `guest` | `guest` | guest |
| `DarkestDungeon3` | `guest` | `guest2` | guest2 |
| `DarkestDungeon` | `guest` | `guest3` | guest3 |
| `DarkestDungeon5`..`8` | `guest` | `guest4`..`guest7` | guest4..guest7 |

The tools read these lines (`tools\shot.py installs_by_role`); no tool names an install itself, so
moving a seat is an edit to two `ddcoop.ini` files.

`role` is what the mod is; `harness_seat` is only the tools' name for that install. Teams (Heroes /
Monsters / Spectators) are set per test (`--teams HHM`: host and first guest on Heroes, guest2 on
Monsters).

## 6. Saves and save points

The mod keeps co-op campaigns in `Documents\Darkest\DDCoop\profile_N`, never in the game's own
slots. The harness uses fixed co-op slots: 1 the **master** (read-only to the tools), 5 the host's
scratch copy, 6, 7, 8 and 0, 2, 3, 4 the guests'. A session never plays the master: it copies a start
into slot 5 first.

**Save points** are those starts — a whole campaign at one moment, as a folder of save files:

| Save point | Stands |
| --- | --- |
| `beginning_dungeon` | the Cove's first room — the default start; the scripted Cove route knows this map |
| `hamlet` | the Hamlet, 50,000 gold and 300 of each heirloom |
| `farmstead` | the Farmstead (waves) |
| `necromancer` | mid-boss: the Necromancer Apprentice |
| `before_campfire` | a room where the party can camp |

The repository ships them in `testsaves\savepoints`; `setup_rig.py` copies them to
`Documents\Darkest\DDCoop\savepoints` and makes `beginning_dungeon` the default start
(`testsaves\seed`). `coop.py session --seed <name>` and `qt.py` tests start from them.

Test **setups** are generated instead of stored: `coop.py session --setup <name>` (or `qt.py` tests with
`setup=`) builds an exact save from a save point by editing values in place -- `tools\setups.py --list`:
`deathsdoor` (the party at 1 HP), `stress95` (at 99 stress), `hound` (Buci and Dog Treats).

They were made with a few Workshop mods enabled. Without those, the game may mention missing mods
when one loads; the tests still run. To make your own: play a co-op campaign to the moment you want,
then in the panel *Co-op saves > Save points* name it (or `python tools\coop.py seed 5` to make the
host's current slot the default start).

## 7. Running tests

```powershell
python tools\qt.py --list                 # the quick tests
python tools\qt.py inv_host monster_pick  # back to back
python tools\coop.py session --three --teams HHM --hand   # a hand test: you play every turn
python tools\coop.py kill                 # stop every game
```

Automated test games run on their **own hidden Windows desktop, muted** (`DDCoopTests`): no window
appears and nothing takes the keyboard. They draw about 30 frames a second there.
`DD_TEST_DESKTOP=visible` shows them. Hand tests (`--hand`) open normal windows, with sound. The tools
only ever close test games, not your own Darkest Dungeon; Steam does show the game as running
while tests run. More in [docs/TESTING.md](TESTING.md).

## 8. Release rigs (optional)

For hand-testing a **release** zip the way a player gets it, keep a few installs with only the
release files: clone them the same way (`tools\Link-P2Install.ps1 -Target ...\DarkestDungeonR1`),
then copy just `dbghelp.dll` from the release zip into each; the mod makes its own `ddcoop.ini`, with
no `[diag]` section and no seat. `tools\hand_test.py` opens windows for that kind of test; roles are chosen in the panel,
as a player would.

## Troubleshooting

| Symptom | Cause |
| --- | --- |
| a test fails at once with "never finished starting up" | the mod isn't installed there, or the game build is unsupported — `python tools\setup_rig.py --check` |
| saves won't load between instances, desyncs with no cause | a clone is on an old game build — `--relink` |
| a change seems to have no effect | a game was running during `Build.ps1 -Install`, so it kept the old DLL |
| a test game looks frozen | take a few samples with `python tools\hang_stack.py <install>`: a RIP that moves is a game *waiting*, not frozen |
| the second game refuses to start | it must be launched by the tools (they set `DD_COOP_ROLE`, which lets a second copy run) |
