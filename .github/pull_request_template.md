## What and why

<!-- The problem (with the cause, if it was a bug) and what this changes. -->

## How it was verified

- [ ] `python tools\all_tests.py short` and the tests this touches — PASS, none unsteady
- [ ] New `Test(...)` in `tools/qt.py` for this change, and it fails on a build without it (or why not)
- [ ] `kProtocolVersion` bumped if any network message changed
- [ ] No developer settings or personal data in shipped files
