r"""CI check: nothing a developer uses can reach a player.

    python tools\check_release_files.py [release dbghelp.dll]

- the release ini template in make_release.py and dist/ddcoop.ini carry no developer setting;
- dist/ddcoop.ini is exactly what make_release.py writes (nobody edited it by hand);
- the given DLL (a build WITHOUT -Dev) has no developer-tools marker.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import make_release  # noqa: E402

BAD = ("[diag]", "[experiment]", "[probe]", "hw_watch", "autoload", "test_", "role=", "harness_seat")
problems = []

shipped = open(os.path.join(make_release.DIST, "ddcoop.ini"), encoding="utf-8-sig").read()
for name, text in (("make_release.py RELEASE_INI", make_release.RELEASE_INI), ("dist/ddcoop.ini", shipped)):
    for bad in BAD:
        if bad in text:
            problems.append("%s contains the developer setting %r" % (name, bad))


def norm(t):
    return "\n".join(line.rstrip() for line in t.replace("\r\n", "\n").strip().split("\n"))


if norm(shipped) != norm(make_release.RELEASE_INI):
    problems.append("dist/ddcoop.ini differs from the template in make_release.py "
                    "(change the template, not the file)")

if len(sys.argv) > 1:
    if b"DDCOOP_DEVELOPER_TOOLS_BUILD" in open(sys.argv[1], "rb").read():
        problems.append("%s is a developer build" % sys.argv[1])

for p in problems:
    print("FAIL:", p)
print("release files: %s" % ("OK" if not problems else "%d problem(s)" % len(problems)))
sys.exit(1 if problems else 0)
