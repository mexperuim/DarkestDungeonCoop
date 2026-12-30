"""Build the player-facing zip from what is already built.

    python tools\\make_release.py

Refuses to package if the DLL is older than any source file, or if the README
names a different version. The shipped ddcoop.ini is written from the template
below -- only settings a player might change. Every other setting comes from
the defaults in dllmain.cpp, which are the tested values, so a developer flag in
a local ini can never leak into a release.
"""
import os
import re
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "DDCoop", "src")
DLL = os.path.join(ROOT, "build", "dbghelp.dll")
DIST = os.path.join(ROOT, "dist")

RELEASE_INI = """\
; DD Co-op settings.
; You normally never edit this file: the in-game panel (F9, then Connection)
; writes these for you.

[net]
; The port the host listens on and the guest connects to (TCP).
port=27351
; The host's address, as typed into "Join a game".
host_ip=127.0.0.1
; The session password (panel: Password / New code). Every player needs the
; host's. Stored here in plain text: never use a password you use elsewhere.
password=

[coop]
; The game never hosts or joins by itself: press Host or Join in the panel (F9)
; each time you play co-op.
; Size of the second window for Splitscreen.
width=1280
height=720

[log]
; 1 = a window showing the co-op log opens with the game (it closes with the
; game). 0 = no window; the log is still saved to ddcoop-*.log next to the game.
window=1
"""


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

    for bad in ("[diag]", "[experiment]", "[probe]", "hw_watch", "autoload", "test_", "role="):
        if bad in RELEASE_INI:
            fail("developer setting %r in the release ini" % bad)

    ini_path = os.path.join(DIST, "ddcoop.ini")
    with open(ini_path, "w", encoding="utf-8", newline="\r\n") as f:
        f.write(RELEASE_INI)
    with open(DLL, "rb") as a, open(os.path.join(DIST, "dbghelp.dll"), "wb") as b:
        b.write(a.read())

    # Every release zip lives in releases\ (local, not in git), one per version.
    os.makedirs(os.path.join(ROOT, "releases"), exist_ok=True)
    out = os.path.join(ROOT, "releases", "DarkestDungeonCoop-v%s.zip" % ver)
    names = ["dbghelp.dll", "ddcoop.ini", "README.md"]
    if os.path.exists(os.path.join(DIST, "CHANGELOG.md")):
        names.append("CHANGELOG.md")
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        for name in names:
            z.write(os.path.join(DIST, name), name)
    print("packaged DD Co-op %s -> %s (%d bytes)" % (ver, out, os.path.getsize(out)))


if __name__ == "__main__":
    main()
