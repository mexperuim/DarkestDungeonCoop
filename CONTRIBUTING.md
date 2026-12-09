# Contributing to DD Co-op

Thanks for helping. Bug reports are the most valuable contribution — Darkest Dungeon was never built
for multiplayer, and most fixes start with a log from a real game.

## Reporting a bug

Open an issue with the **Bug report** template, or post on the
[Nexus page](https://www.nexusmods.com/darkestdungeon/mods/2282). Include:

- the mod version and how many players; who saw it (host, a guest, everyone);
- where it happened (Hamlet, a fight, a corridor, camp, the menu) and what went wrong, in a sentence;
- the logs: `ddcoop-host.log` / `ddcoop-guest.log` from `_windows\win64` on **every** PC, or the
  panel's one-click bug report (it masks IP addresses, user and PC names, Steam ids and e-mail).

Please don't post raw logs anywhere public without checking them first.

## Changing the code

1. Read [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) and [`docs/BUILDING.md`](docs/BUILDING.md).
2. Set up a test rig once ([`docs/DEV-RIG.md`](docs/DEV-RIG.md): `python tools\setup_rig.py`); after
   that, `.\Build.ps1 -Config Release -Dev -Install` installs each new developer build.
3. Reproduce the problem with a quick test, fix it, and add a `Test(...)` to `tools/qt.py` that
   proves the fix ([`docs/TESTING.md`](docs/TESTING.md)). Run the tests you touched, and
   `python tools\qt.py --group regress` for anything in the fight or sync code.
4. Work on a branch (`fix/...`, `feature/...`, `docs/...`), never on `main`, and open a pull request
   using the template. The `build` check must pass; pull requests are squash-merged.

By contributing you agree your change is used under the terms in [`LICENSE`](LICENSE).

### Rules for engine-facing code

These come from real crashes and desyncs; pull requests that break them will be asked to change.

- **Never trust leaked function names** — they come from a different build. Find things by string
  anchors, RTTI class names or cross-references in *this* build, and say how you found them in a
  comment next to the address ([`docs/REVERSE-ENGINEERING.md`](docs/REVERSE-ENGINEERING.md)).
- **Only write a value the engine would write itself, at a point it would write it.** Prefer calling
  the engine's own function over poking fields.
- **State, not clicks.** A replayed input is only a view; anything that must agree between games needs
  a state-based check and repair beside it.
- **No time-based fixes.** The game is turn-based: detect stalls and desyncs from reported state,
  never "after N seconds".
- **Prove an instrument fires before believing its silence**, and remove probes once they have answered.
- Anything a player may see in a log is written in plain language.
- Releases never carry developer settings; only `tools/make_release.py` packages a release.

### Network protocol

Changing or adding a message means bumping `kProtocolVersion` in `DDCoop/src/net.h` — players on
different protocols refuse to connect, by design. The steps are in the architecture doc.

## Style

C++17, MSVC. Match the surrounding code: `namespace ddc`, `constexpr ptrdiff_t k...` for engine
addresses with a comment saying how each was found, `Logf` for anything worth seeing in a log, and
comments that explain *why* — the cause of the bug a line prevents.
