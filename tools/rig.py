"""Where the game installs of this developer rig are. Every tool imports this instead of
hardcoding paths.

    COMMON   the Steam library's steamapps\\common folder holding DarkestDungeon and its clones
    GAME     COMMON\\DarkestDungeon (the real install; the clones are DarkestDungeon2..8)
    EXE      GAME\\_windows\\win64\\Darkest.exe

COMMON is, in order: the DD_STEAM_COMMON environment variable; the Steam library that holds
Darkest Dungeon (Steam's libraryfolders.vdf); the repository's own location if it sits inside
the game folder (the original rig: <common>\\DarkestDungeon\\_CoopModDev); C:\\Games\\steamapps\\common.

    python tools\\rig.py          print what was found and every install's role
"""
import os
import re
import sys

APP_ID = "262060"   # Darkest Dungeon
REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def _steam_libraries():
    roots = []
    try:
        import winreg
        for hive, key in ((winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam"),
                          (winreg.HKEY_LOCAL_MACHINE, r"SOFTWARE\WOW6432Node\Valve\Steam")):
            try:
                with winreg.OpenKey(hive, key) as k:
                    for name in ("SteamPath", "InstallPath"):
                        try:
                            roots.append(winreg.QueryValueEx(k, name)[0])
                        except OSError:
                            pass
            except OSError:
                pass
    except ImportError:
        pass
    libs = []
    for r in roots:
        vdf = os.path.join(r, "steamapps", "libraryfolders.vdf")
        try:
            text = open(vdf, encoding="utf-8", errors="replace").read()
        except OSError:
            continue
        # each library block: "path" "...", then its "apps" { "262060" ... }
        for block in re.split(r'\n\s*"\d+"\s*\n', text):
            m = re.search(r'"path"\s*"([^"]+)"', block)
            if m and ('"%s"' % APP_ID) in block:
                libs.append(m.group(1).replace("\\\\", "\\"))
    return libs


def _find_common():
    env = os.environ.get("DD_STEAM_COMMON")
    if env:
        return env
    for lib in _steam_libraries():
        c = os.path.join(lib, "steamapps", "common")
        if os.path.isfile(os.path.join(c, "DarkestDungeon", "_windows", "win64", "Darkest.exe")):
            return c
    parent = os.path.dirname(REPO)          # <common>\DarkestDungeon when the repo sits inside it
    if os.path.isfile(os.path.join(parent, "_windows", "win64", "Darkest.exe")):
        return os.path.dirname(parent)
    return r"C:\Games\steamapps\common"


COMMON = _find_common()
GAME = os.path.join(COMMON, "DarkestDungeon")
EXE = os.path.join(GAME, "_windows", "win64", "Darkest.exe")


def install(n=1):
    """Install n: 1 = DarkestDungeon (the real one), 2..8 = the clones DarkestDungeon2..8."""
    return GAME if n == 1 else GAME + str(n)


def win64(path):
    return os.path.join(path, "_windows", "win64")


def log(install_name, role):
    """The mod's log in one install: role 'host' or 'guest'."""
    return os.path.join(win64(os.path.join(COMMON, install_name)), "ddcoop-%s.log" % role)


if __name__ == "__main__":
    print("steamapps\\common : %s" % COMMON)
    print("game exe         : %s %s" % (EXE, "(found)" if os.path.isfile(EXE) else "(MISSING)"))
    for n in range(1, 9):
        p = install(n)
        if not os.path.isdir(p):
            continue
        ini = os.path.join(win64(p), "ddcoop.ini")
        keys = {}
        try:
            for line in open(ini, encoding="utf-8-sig", errors="replace"):
                m = re.match(r"\s*(role|harness_seat)\s*=\s*(\S+)", line)
                if m:
                    keys[m.group(1)] = m.group(2)
        except OSError:
            pass
        mod = os.path.isfile(os.path.join(win64(p), "dbghelp.dll"))
        print("  %-18s role=%-6s seat=%-7s mod=%s" % (os.path.basename(p), keys.get("role", "-"),
              keys.get("harness_seat", "-"), "yes" if mod else "no"))
    sys.exit(0)
