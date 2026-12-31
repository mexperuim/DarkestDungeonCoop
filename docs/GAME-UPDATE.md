# When Darkest Dungeon is updated

The mod switches itself off on a game version it does not know, so nothing breaks for players. To carry
it over:

```powershell
python tools\update_game.py            # look: what moved, and what needs a person
python tools\update_game.py --apply    # write dd_offsets.h, build, run the quick tests
python tools\update_game.py --accept   # after they passed: the released mod runs on this version
```

It compares the two game files (about 2 minutes) for every address and field position in
`DDCoop\src\dd_offsets.h` -- the only place they are allowed; the build checks it.

- **It never guesses.** An address counts only if its function, or every reference to it, is the same in both
  versions. A position counts as moved only if changed functions say so clearly. Everything else is listed for
  a person, and nothing is written until that list is empty.
- **It stops at the first problem** and says which one.
- **The version lock stays** until `--accept`, which refuses unless the tests passed on exactly this source.

Tried on two real updates whose right answers were known: 262 right, 20 questions, 0 wrong (November 2026;
the rules were tuned on this one) and 200 right, 4 questions, 0 wrong (September 2026; never seen before).

After an update the test installs need the new game file too: `tools\Link-P2Install.ps1`.
Then look at the log of one fight before accepting: the tests cannot see everything.
