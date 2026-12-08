"""Set up (or check) a developer test rig: one PC, several game installs that play each other.

    python tools\\setup_rig.py                 a 3-player rig (host + 2 guests); safe to rerun
    python tools\\setup_rig.py --players 8     up to 8 installs
    python tools\\setup_rig.py --relink        re-clone every install (after a Steam game update)
    python tools\\setup_rig.py --check         only report; change nothing

What it does, in order (docs\\DEV-RIG.md explains each step):
  1. finds the game (tools\\rig.py: DD_STEAM_COMMON, else Steam's library list);
  2. makes DarkestDungeon2..N as HARDLINK CLONES of DarkestDungeon (tools\\Link-P2Install.ps1:
     a few MB each, not 3.6 GB) -- and flags clones left on an old game build;
  3. builds a developer build and installs it into every install (Build.ps1 -Dev -Install);
  4. gives each install its seat: DarkestDungeon2 = host, DarkestDungeon = guest,
     DarkestDungeon3..8 = guest with harness_seat guest2..guest7;
  5. copies the repository's test save points (testsaves\\savepoints) into
     Documents\\Darkest\\DDCoop\\savepoints, and makes the Cove one the default session start.
Nothing outside those installs and the DDCoop save folder is touched.
"""
import os
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rig  # noqa: E402

REPO = rig.REPO
SAVEPOINTS_SRC = os.path.join(REPO, "testsaves", "savepoints")
SAVEPOINTS_DST = os.path.join(os.environ.get("USERPROFILE", ""), "Documents", "Darkest", "DDCoop",
                              "savepoints")
DEFAULT_SEED = os.path.join(REPO, "testsaves", "seed")


def say(ok, text):
    print("  [%s] %s" % ("ok" if ok else "!!", text))
    return ok


def seat_of(n):
    """(role, harness_seat) for install n (1 = DarkestDungeon)."""
    if n == 2:
        return "host", None
    if n == 1:
        return "guest", None
    return "guest", "guest%d" % (n - 1)


def set_ini(path, section, key, value):
    """Set [section] key=value in an ini, keeping everything else (like tools\\ini_set.py)."""
    lines = open(path, encoding="utf-8-sig").read().splitlines() if os.path.exists(path) else []
    out, in_sec, done, seen_sec = [], False, False, False
    for line in lines:
        s = line.strip()
        if s.startswith("["):
            if in_sec and not done:
                out.append("%s=%s" % (key, value))
                done = True
            in_sec = s.strip("[]").lower() == section
            seen_sec = seen_sec or in_sec
        elif in_sec and s.split("=", 1)[0].strip().lower() == key:
            if not done:
                out.append("%s=%s" % (key, value))
                done = True
            continue
        out.append(line)
    if not done:
        if not seen_sec:
            out.append("[%s]" % section)
        out.append("%s=%s" % (key, value))
    open(path, "w", encoding="utf-8").write("\n".join(out) + "\n")


def same_file(a, b):
    try:
        return os.path.samefile(a, b)
    except OSError:
        return False


def main(argv):
    check = "--check" in argv
    relink = "--relink" in argv
    players = int(argv[argv.index("--players") + 1]) if "--players" in argv else 3
    players = max(2, min(8, players))
    ok_all = True

    print("1. the game")
    if not say(os.path.isfile(rig.EXE), "Darkest.exe at %s" % rig.EXE):
        print("     set DD_STEAM_COMMON to your steamapps\\common folder and rerun")
        return 1

    print("2. test installs (hardlink clones)")
    running = subprocess.run(["tasklist", "/FI", "IMAGENAME eq Darkest.exe"], capture_output=True,
                             text=True).stdout
    for n in range(2, players + 1):
        target = rig.install(n)
        exe = os.path.join(rig.win64(target), "Darkest.exe")
        exists = os.path.isfile(exe)
        fresh = exists and same_file(exe, rig.EXE)
        if exists and fresh and not relink:
            say(True, "%s (a clone of the current game build)" % os.path.basename(target))
            continue
        if check:
            ok_all &= say(False, "%s %s" % (os.path.basename(target),
                                            "is on an OLD game build -- run with --relink" if exists
                                            else "missing"))
            continue
        if "Darkest.exe" in running:
            print("     close every Darkest Dungeon window first (the files are locked)")
            return 1
        r = subprocess.call(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                             os.path.join(REPO, "tools", "Link-P2Install.ps1"),
                             "-Source", rig.GAME, "-Target", target])
        ok_all &= say(r == 0, "%s cloned" % os.path.basename(target))

    print("3. developer build, installed everywhere")
    if not check:
        r = subprocess.call(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File",
                             os.path.join(REPO, "Build.ps1"), "-Config", "Release", "-Dev", "-Install",
                             "-GameDir", rig.GAME])
        ok_all &= say(r == 0, "Build.ps1 -Dev -Install")
    for n in range(1, players + 1):
        dll = os.path.join(rig.win64(rig.install(n)), "dbghelp.dll")
        ok_all &= say(os.path.isfile(dll), "mod in %s" % os.path.basename(rig.install(n)))

    print("4. seats")
    for n in range(1, players + 1):
        ini = os.path.join(rig.win64(rig.install(n)), "ddcoop.ini")
        role, seat = seat_of(n)
        if not check:
            set_ini(ini, "coop", "role", role)
            if seat:
                set_ini(ini, "coop", "harness_seat", seat)
        have = {}
        try:
            for line in open(ini, encoding="utf-8-sig", errors="replace"):
                k, _, v = line.strip().partition("=")
                if k.strip() in ("role", "harness_seat"):
                    have[k.strip()] = v.strip()
        except OSError:
            pass
        right = have.get("role") == role and have.get("harness_seat") == seat
        ok_all &= say(right, "%-18s role=%s%s%s" % (
            os.path.basename(rig.install(n)), role, (" harness_seat=" + seat) if seat else "",
            "" if right else "  (ini says %s)" % (have or "nothing")))

    print("5. save points")
    if os.path.isdir(SAVEPOINTS_SRC):
        for name in sorted(os.listdir(SAVEPOINTS_SRC)):
            dst = os.path.join(SAVEPOINTS_DST, name)
            if os.path.isdir(dst):
                say(True, "%s (already there, left alone)" % name)
            elif not check:
                shutil.copytree(os.path.join(SAVEPOINTS_SRC, name), dst)
                say(True, "%s copied" % name)
            else:
                ok_all &= say(False, "%s missing" % name)
    cove = os.path.join(SAVEPOINTS_SRC, "beginning_dungeon")
    if not os.path.isdir(DEFAULT_SEED) and os.path.isdir(cove) and not check:
        shutil.copytree(cove, DEFAULT_SEED)
    ok_all &= say(os.path.isdir(DEFAULT_SEED), "default session start (testsaves\\seed)")

    print("\n%s" % ("rig ready -- try:  python tools\\qt.py inv_host" if ok_all
                    else "something above needs attention"))
    return 0 if ok_all else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
