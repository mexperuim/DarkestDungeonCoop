"""Build the player-facing zip from what is already built.

    python tools\\make_release.py

Refuses to package if the DLL is older than any source file, or if the README
names a different version. There is NO ddcoop.ini in the zip: it would replace a
player's own on every update, and with it the number hosts know them by. The mod
writes a fresh one where there is none (settings_file.cpp) -- only settings a
player might change; every other one comes from the defaults in dllmain.cpp, which
are the tested values.
"""
import os
import re
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "DDCoop", "src")
DLL = os.path.join(ROOT, "build", "dbghelp.dll")
DIST = os.path.join(ROOT, "dist")


def fresh_ini():
    """The ddcoop.ini the mod writes where there is none (settings_file.cpp)."""
    text = open(os.path.join(SRC, "settings_file.cpp"), encoding="utf-8").read()
    return re.search(r'R"INI\((.*?)\)INI"', text, re.S).group(1)


def zip_names():
    return ["dbghelp.dll", "README.md"] + (["CHANGELOG.md"] if os.path.exists(os.path.join(DIST, "CHANGELOG.md")) else [])


DEV_SETTINGS = ("[diag]", "[experiment]", "[probe]", "hw_watch", "autoload", "test_", "role=", "harness_seat")


def fail(msg):
    print("RELEASE REFUSED:", msg)
    sys.exit(1)


def main():
    ver = re.search(r'#define DDCOOP_VERSION "([^"]+)"',
                    open(os.path.join(SRC, "version.h"), encoding="utf-8").read()).group(1)

    if not os.path.exists(DLL):
        fail("no build at %s -- run Build.ps1 first" % DLL)
    newest = max(os.path.getmtime(os.path.join(SRC, f)) for f in os.listdir(SRC))
    if os.path.getmtime(DLL) < newest:
        fail("the DLL is older than the source -- run Build.ps1 first")

    if b"DDCOOP_DEVELOPER_TOOLS_BUILD" in open(DLL, "rb").read():
        fail("this is a DEVELOPER build (Build.ps1 -Dev) -- build without -Dev first")

    # No path of anybody's home folder, real or made up, in either text encoding.
    dll = open(DLL, "rb").read().lower()
    for bad in ("users\\", "users/"):
        for enc in ("ascii", "utf-16-le"):
            if bad.encode(enc) in dll:
                fail("the DLL holds a home-folder path (%r, %s)" % (bad, enc))

    readme = open(os.path.join(DIST, "README.md"), encoding="utf-8").read()
    m = re.search(r"v(\d+\.\d+(?:\.\d+)?)", readme.splitlines()[0])
    if not m or not ver.startswith(m.group(1)):
        fail("README title says %s, the DLL is %s" % (m.group(1) if m else "?", ver))

    ini = fresh_ini()
    for bad in DEV_SETTINGS:
        if bad in ini:
            fail("developer setting %r in the ini the mod writes" % bad)

    with open(DLL, "rb") as a, open(os.path.join(DIST, "dbghelp.dll"), "wb") as b:
        b.write(a.read())

    # Every release zip lives in releases\ (local, not in git), one per version.
    os.makedirs(os.path.join(ROOT, "releases"), exist_ok=True)
    out = os.path.join(ROOT, "releases", "DarkestDungeonCoop-v%s.zip" % ver)
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        for name in zip_names():
            z.write(os.path.join(DIST, name), name)
    print("packaged DD Co-op %s -> %s (%d bytes)" % (ver, out, os.path.getsize(out)))


if __name__ == "__main__":
    main()
