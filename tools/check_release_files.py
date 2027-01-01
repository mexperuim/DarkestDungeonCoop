r"""CI check: nothing a developer uses can reach a player.

    python tools\check_release_files.py [release dbghelp.dll]

- the ddcoop.ini the mod writes where there is none (settings_file.cpp) has no developer setting;
- there is no dist/ddcoop.ini: in a zip it would replace the player's own;
- the given DLL (a build WITHOUT -Dev) has no developer-tools marker.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import make_release  # noqa: E402

problems = []

ini = make_release.fresh_ini()
for bad in make_release.DEV_SETTINGS:
    if bad in ini:
        problems.append("settings_file.cpp contains the developer setting %r" % bad)
if os.path.exists(os.path.join(make_release.DIST, "ddcoop.ini")):
    problems.append("dist/ddcoop.ini exists; a release must not carry one")

if len(sys.argv) > 1:
    if b"DDCOOP_DEVELOPER_TOOLS_BUILD" in open(sys.argv[1], "rb").read():
        problems.append("%s is a developer build" % sys.argv[1])

for p in problems:
    print("FAIL:", p)
print("release files: %s" % ("OK" if not problems else "%d problem(s)" % len(problems)))
sys.exit(1 if problems else 0)
