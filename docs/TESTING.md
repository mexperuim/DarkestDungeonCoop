# Testing

Multiplayer is tested on **one PC**, with several game installs playing each other. To set up such a
rig from nothing, see [DEV-RIG.md](DEV-RIG.md) (`python tools\setup_rig.py`).

## Test installs

`DarkestDungeon` plus hardlink clones `DarkestDungeon2` … `DarkestDungeon8` (`tools\Link-P2Install.ps1
-Target <folder>` makes one; it costs almost no disk). Each has its own `ddcoop.ini` with
`[coop] role=host|guest` and a harness seat name. By convention the host is `DarkestDungeon2`, the
first guest `DarkestDungeon`, the second `DarkestDungeon3` (the "Monsters" player in 3-player tests).

Co-op campaigns live in `Documents\Darkest\DDCoop`, never in the game's own save slots. Test starting
points ("save points") live in `Documents\Darkest\DDCoop\savepoints\<name>` (`beginning_dungeon` —
the Cove, the default; `hamlet`, `farmstead`, `necromancer` ...). Exact cases are generated from them:
`--setup deathsdoor|stress95|hound` (`tools\setups.py`).

Test games run **behind every other window and never take focus** (`[diag] background_window=1`, set
by the harness), so the PC stays usable. Do not minimize them by hand.

## What to run when — `tools/all_tests.py`

One command over every test tool, and one table (`research\all_tests\<date>_<time>\table.md`):

| When | Command | Takes |
| --- | --- | --- |
| after every change | `python tools\all_tests.py quick` (no game) | seconds |
| after a fix | `python tools\all_tests.py <its test> <the tests it touches>` | minutes |
| before a release | the same, for everything that changed since the last one (`git diff <last tag>`) | see the limits |
| when the PC is idle | `python tools\all_tests.py short`, `release` (with a whole Cove expedition) or `full` | 11 minutes to 5 hours |

**Limits before a release** (since 2027-01-01), all runs together, repeats included:

| Release | What is tested | At most |
| --- | --- | --- |
| bug fix | the fixed thing, what shares its changed code, and that the finished zip starts | 15 minutes |
| new feature | the feature, what shares its changed code, and that the finished zip starts | 30 minutes |

- Write the list before the first run. Each test on it names the changed code it is for; no name, no test.
- What passed stays passed while the code it covers is unchanged. A new build or zip is no reason to repeat it.
- The big sets never hold a release. They run when the PC is idle.
- An unrelated test that fails is written down and does not hold the release, unless saves are lost, a game crashes
  or the games differ.
- **A desync check that fires is always investigated to its cause**, in whatever test, before the release.
- The release note names what was not tested.

A failing test runs once more. If it passes then, it is **UNSTEADY**, not passed: find the cause, repair the
test or take it out. `--list` shows what there is.

**A new test must fail without its fix.** Build the source without the fix in a copy of the folder, then
`python tools\all_tests.py <test> --old <that copy>\build\dbghelp.dll`. The test installs get their own
build back afterwards.

## Quick tests — `tools/qt.py`

Short, single-goal tests fired back to back:

```powershell
python tools\qt.py --list                  # tests and groups
python tools\qt.py inv_host inv_guest      # these, one after another
python tools\qt.py --group regress         # the regression set
```

Every test is one thing: a **start** (a save point via `coop.py session`, or the walk to the first
Cove fight via `cove_walk.py`), the **`[diag]` switches** that make the thing happen inside the game
(no scripted clicks), and the **log lines that prove it**, optionally ordered. A test ends the moment
it is decided: every PASS line seen, or any failure — a desync, a stall, an exception, a `FAULTED`
engine call, a crash dump, a fight that stopped moving for a minute, or its time budget. Optional
post-checks run on the copied logs (`check_fight.py`; target checks through a guid pairing).

Logs and a summary: `research\qt_<date>\<HHMMSS>_<test>\` and `research\qt_<date>\summary.txt`.

**Adding a test** is one `Test(...)` entry in `tools/qt.py`. Prefer a save point standing next to the
thing over a walk, and a `[diag]` switch that *does* the thing over waiting for it. Every fix gets a
test.

Per-player switches: `host=`, `guests=` (every guest), `first_guest=` (the first guest only),
`only_guest2=` (the second guest only).

## Other tools

| Tool | Use |
| --- | --- |
| `tools/coop.py` | launch/kill/drive sessions: `session --three --teams HHM [--seed <save point>] [--hand]` |
| `tools/coop.py session ... --hand` | a hand test: nothing plays a turn but the people at the keyboard |
| `tools/regress.py` | the long scenario battery (whole expeditions); only when a full regression is wanted |
| `tools/check_fight.py host.log guest.log` | did one fight play out the same on both games |
| `tools/check_run.py host.log guest.log` | a whole session's consistency |
| `tools/hang_stack.py <install>` | where a live game's main thread is; take several samples — a moving RIP is waiting, not frozen |
| `tools/dump_stack.py <dmp>` | the probable stack in one of the mod's crash dumps |

## Logs

`<install>\_windows\win64\ddcoop-host.log` / `ddcoop-guest.log`. Developer builds log verbosely
(every battle state, every decision with its dice). `DECISION #n` lines are the backbone of every
check: the same decision number must show the same actor, skill and targets on every game.
