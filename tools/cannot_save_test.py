"""A guest whose PC cannot save the host's campaign.

    python tools\\cannot_save_test.py            all four
    python tools\\cannot_save_test.py name       a Documents folder in letters outside the PC's code page
    python tools\\cannot_save_test.py folder     ... and the game itself in such a folder: settings, log, bug report
    python tools\\cannot_save_test.py busy       another program holds a save file open, then lets go (needs `name` before it)
    python tools\\cannot_save_test.py blocked    Windows refuses to write there, then allows it

The guest gets a Documents folder of its own (DD_TEST_DOCUMENTS), so nobody's saves are touched.
"""
import getpass
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import camp_test as t  # noqa: E402
import coop  # noqa: E402

DOCS = os.path.join(tempfile.gettempdir(), "ddcoop_docs \u0141ukasz \u0418\u0432\u0430\u043d \u4e2d\u6587")
GAME = os.path.join(tempfile.gettempdir(), "ddcoop_game \u0418\u0433\u0440\u044b \u4e2d\u6587")
SAVES = os.path.join(DOCS, "Darkest", "DDCoop")
IN = r"this game has co-op slot \d+ to itself"


def log(role, whole=t.log):
    try:
        return whole(role)
    except FileNotFoundError:            # the game is starting: its log is being rotated
        return ""


t.log = log


def start(*flags):
    os.environ["DD_TEST_DOCUMENTS_GUEST"] = DOCS
    for r in ("host", "guest"):          # the last run's words are not this run's
        lp = coop.log_path(coop.install_for(r))
        if os.path.exists(lp):
            os.replace(lp, lp + ".prev")
        open(lp, "w").close()
    return subprocess.Popen([t.PY, os.path.join(t.HERE, "coop.py"), "session", *flags], stdout=subprocess.DEVNULL)


def stop(p):
    p.kill()
    subprocess.call([t.PY, os.path.join(t.HERE, "coop.py"), "kill"], stdout=subprocess.DEVNULL)


def name():
    shutil.rmtree(DOCS, ignore_errors=True)
    os.makedirs(DOCS)
    p = start()
    t.expect(t.wait("guest", r"save transfer: wrote (\d+) of \1 file", 90), "the campaign is saved under that name")
    t.expect(t.wait("guest", IN, 60), "the guest is in the campaign")
    stop(p)


def folder():
    shutil.rmtree(DOCS, ignore_errors=True)
    os.makedirs(DOCS)
    if os.path.lexists(GAME):
        os.rmdir(GAME)                  # the link only
    subprocess.check_call(["cmd", "/c", "mklink", "/J", GAME, coop.install_for("guest")], stdout=subprocess.DEVNULL)
    os.environ["DD_TEST_FOLDER_GUEST"] = GAME
    p = start("--guest-flags", "test_shared_log=3")
    try:
        t.expect(t.wait("guest", r"the host accepted the password", 90), "log written, settings read (the password)")
        t.expect(t.wait("guest", IN, 90), "the guest is in the campaign")
        t.expect(t.wait("guest", r"TEST bug report saved", 90), "the bug report is saved")
        zips = glob.glob(os.path.join(SAVES, "bug-reports", "*.zip"))
        names = zipfile.ZipFile(zips[-1]).namelist() if zips else []
        t.expect("ddcoop-guest.log" in names and "ddcoop.ini" in names, "with the log and the settings in it")
    finally:
        stop(p)
        os.rmdir(GAME)
        del os.environ["DD_TEST_FOLDER_GUEST"]
        coop.ini_set(coop.install_for("guest"), "diag", test_shared_log=0)


def busy():
    slot = next(d for d, _, files in os.walk(SAVES) if "persist.estate.json" in files)
    path = os.path.join(slot, "persist.estate.json")
    open(path, "ab").write(b"old")
    held = open(path, "rb")             # shared for reading and writing, not for replacing
    p = start()
    t.expect(t.wait("guest", r"is in use by another program", 90), "the guest waits for the file")
    time.sleep(5)                       # longer than the second it used to allow
    t.expect("save transfer: wrote" not in t.log("guest"), "nothing is replaced meanwhile")
    held.close()
    t.expect(t.wait("guest", r"save transfer: wrote (\d+) of \1 file", 10), "in place once the file is free")
    t.expect(t.wait("guest", IN, 60), "the guest is in the campaign")
    stop(p)


def blocked():
    os.makedirs(SAVES, exist_ok=True)
    shutil.rmtree(os.path.join(SAVES, "joined"), ignore_errors=True)
    me = getpass.getuser()
    subprocess.check_call(["icacls", SAVES, "/deny", me + ":(OI)(CI)(WD,AD)"], stdout=subprocess.DEVNULL)
    p = start()
    try:
        t.expect(t.wait("guest", r"failed with Windows error \d+", 90), "the guest says Windows' reason")
        t.expect("disk is full" not in t.log("guest"), "it does not blame the disk")
        t.expect(t.wait("host", r"cannot load this campaign -- Windows on their PC", 20), "the host is told")
        subprocess.call([t.PY, os.path.join(t.HERE, "coop.py"), "shot"], stdout=subprocess.DEVNULL)
    finally:
        subprocess.check_call(["icacls", SAVES, "/remove:d", me], stdout=subprocess.DEVNULL)
    p.kill()
    t.expect(t.wait("host", r"cannot load this campaign[\s\S]*sync barrier: released", 5), "the host is not held")
    coop.kill_all("guest")
    coop.launch("guest", 6)             # the player allows it and starts the game again
    t.expect(t.wait("guest", IN, 90), "allowed: the guest is in the campaign")
    t.expect(t.wait("host", r"the notice is taken down", 30), "the host's notice goes away")
    stop(p)


if __name__ == "__main__":
    for case in sys.argv[1:] or ["name", "folder", "busy", "blocked"]:
        print(case, flush=True)
        {"name": name, "folder": folder, "busy": busy, "blocked": blocked}[case]()
    shutil.rmtree(DOCS, ignore_errors=True)
    print("FAIL" if t.bad else "PASS")
    sys.exit(bool(t.bad))
