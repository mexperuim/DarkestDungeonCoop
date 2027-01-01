"""Updating the mod keeps the player's settings, and a new player gets a fresh settings file.

    python tools\\update_test.py            both
    python tools\\update_test.py update     a guest copies every file of a release over its own, and is still Player 2
    python tools\\update_test.py fresh      a game without a ddcoop.ini makes one; the next start leaves it alone
"""
import os
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import camp_test as t  # noqa: E402
import coop  # noqa: E402
import make_release  # noqa: E402
import return_test as back  # noqa: E402

INSTALL = coop.install_for("guest")       # read now: the seat stands in the ini
FOLDER = coop.win64(INSTALL)
INI = os.path.join(FOLDER, "ddcoop.ini")
MADE = "there was no ddcoop.ini"


def update():
    back.start()
    before = open(INI, "rb").read()
    coop.kill_all("guest")
    t.expect(t.wait("host", r"Player 2 lost", 30), "the host sees Player 2 go")
    names = make_release.zip_names()
    t.expect("ddcoop.ini" not in names, "a release brings no ddcoop.ini: %s" % ", ".join(names))
    for n in names:
        src = make_release.DLL if n == "dbghelp.dll" else os.path.join(make_release.DIST, n)
        shutil.copyfile(src, os.path.join(FOLDER, n))
        if n != "dbghelp.dll":
            os.remove(os.path.join(FOLDER, n))
    t.expect(open(INI, "rb").read() == before, "the settings are untouched")
    back.back("guest", 2)
    subprocess.call([t.PY, os.path.join(t.HERE, "coop.py"), "kill"], stdout=subprocess.DEVNULL)


def once():
    """One start of the guest's game with whatever settings file it finds. Returns its log."""
    log = os.path.join(FOLDER, "ddcoop-guest.log")
    if os.path.exists(log):
        os.replace(log, log + ".prev")
    env = dict(os.environ, DD_COOP_ROLE="guest")
    p = coop._start_hidden([os.path.join(FOLDER, "Darkest.exe"), "-skiptutorial", "-skipfeflowintro", "-nomusic"],
                           INSTALL, env)
    t.log = lambda role: open(log, encoding="utf-8", errors="replace").read() if os.path.exists(log) else ""
    t.wait("guest", r"trinket sync ON", 60)
    text = t.log("guest")
    subprocess.call(["taskkill", "/F", "/PID", str(p.pid)], stdout=subprocess.DEVNULL)
    t.time.sleep(2)
    return text


def fresh():
    keep, log = INI + ".update_test", t.log
    os.replace(INI, keep)
    try:
        said = once()
        t.expect(MADE in said, "no settings file: the log says one was made")
        text = open(INI, "rb").read().replace(b"\r\n", b"\n").decode("ascii") if os.path.exists(INI) else ""
        kept = [l for l in make_release.fresh_ini().split("\n") if l.strip() and l not in text.split("\n")]
        t.expect(text and not kept, "it holds every line of the fresh one" + (": missing %s" % kept if kept else ""))
        with open(INI, "a") as f:
            f.write("; a line of the player's own\n")
        said = once()
        t.expect("trinket sync ON" in said and MADE not in said, "the next start finds it")
        t.expect("a line of the player's own" in open(INI).read(), "and leaves it alone")
    finally:
        t.log = log
        os.replace(keep, INI)


if __name__ == "__main__":
    try:
        for case in sys.argv[1:] or ["update", "fresh"]:
            print(case, flush=True)
            {"update": update, "fresh": fresh}[case]()
    finally:
        subprocess.call([t.PY, os.path.join(t.HERE, "coop.py"), "kill"], stdout=subprocess.DEVNULL)
    print("FAIL" if t.bad else "PASS")
    sys.exit(bool(t.bad))
