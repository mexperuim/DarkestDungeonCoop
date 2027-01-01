# Releasing

1. Bump `DDCOOP_VERSION` in `DDCoop/src/version.h`, the version line in `dist/README.md`, and add a
   section to `dist/CHANGELOG.md` (plain language: what a player notices).
2. If any network message changed, bump `kProtocolVersion` in `DDCoop/src/net.h` — players on
   different protocols refuse to connect, with a message saying so.
3. Build a **release** build (no `-Dev`): `.\Build.ps1 -Config Release`.
4. Package: `python tools\make_release.py` → `releases\DarkestDungeonCoop-v<version>.zip`.
   It is the only way to package. It refuses a stale DLL, a version mismatch, or a developer build,
   and puts no `ddcoop.ini` in the zip: it would replace the player's own on every update. The mod
   writes a fresh one where there is none (`DDCoop/src/settings_file.cpp`).
5. Hand-test the zip on clean installs (release files only, an empty co-op folder) before it goes out.

## Never ships

- `[diag]`, `[experiment]` and `[probe]` settings (a release build ignores them anyway).
- Logs, crash dumps or saves from anyone's PC.
- Anything personal in a log a player may share: the mod masks IP addresses, user names, PC names,
  Steam ids and e-mail addresses in bug reports.
