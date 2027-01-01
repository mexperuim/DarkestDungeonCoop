"""Drive a co-op test session without a person at the keyboard.

    python tools\\coop.py kill                    stop every running Darkest
    python tools\\coop.py launch                  host + guest, dev flags on
    python tools\\coop.py launch --only host
    python tools\\coop.py status                  what is running, and where each side is
    python tools\\coop.py do host "click 640 630" "sleep 2000"
    python tools\\coop.py shot                    both, PNGs under %TEMP%\\ddcoop-shots
    python tools\\coop.py wait host "in a raid" --timeout 60
    python tools\\coop.py session                 seed -> host slot, both into the dungeon, shots
    python tools\\coop.py session --guest-plays   same, but a test player answers the guest's monster panel
    python tools\\coop.py session --pvp           the guest commands the monsters (default: the game does)
    python tools\\coop.py session --three         a third player (DarkestDungeon3, "guest2") joins too
    python tools\\coop.py session --three --teams HHM --hand   a HAND TEST: nothing plays a turn but you
    DD_TEST_SIZE_GUEST=1680,720 python tools\\coop.py session   that side's window at another size
    python tools\\coop.py session --game-args "-firstroombattle x"   dev flags, identical on both games
    python tools\\coop.py seed [slot]             keep that slot (default 5) as the session start

Roles come from [coop] role in each install's ddcoop.ini; DD_COOP_ROLE is set on
the process too, which is what the mod's single-instance bypass reads.

The dev switches this turns on ([diag] screenshot, remote_input) are test-only
and never appear in a release -- make_release.py writes the shipped ini itself.
"""
import os
import re
import shutil
import stat
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rig                                                # noqa: E402
import shot as shotlib                                    # noqa: E402

INSTALLS = shotlib.INSTALLS
# background_window: automated test games run off-screen, never take focus (window_label.cpp);
# a hand test (--hand) turns it off -- the person needs to see them.
DEV_FLAGS = {"screenshot": 1, "remote_input": 1, "sticky_role": 1, "background_window": 1}

# WHERE THE CO-OP CAMPAIGNS ACTUALLY LIVE.
#
# Not Documents\Darkest\profile_N. The mod redirects every save into
# Documents\Darkest\DDCoop\profile_N so the player's own saves are never read
# or written -- which means a sandbox built in the game's ordinary save folder
# protects nothing at all, because nothing ever opens it. This was found the
# hard way: a run that was supposed to be playing a copy was playing the real
# co-op campaign, slot 1, and saving it.
#
# The PvE mod keeps its campaigns apart (DDCoop\src\flavor.h): set
# DDCOOP_FLAVOR=pve when the installs carry the PvE build.
FLAVOR = os.environ.get("DDCOOP_FLAVOR", "pvp").lower()
COOP_ROOT = os.path.join(os.environ.get("USERPROFILE", ""),
                         "Documents", "Darkest", "DDCoopPvE" if FLAVOR == "pve" else "DDCoop")

# MASTER is the campaign worth keeping and is only ever READ. Each session
# copies it into the scratch slot the host plays, so a fight lost or a hero
# killed by an automated run lands on the copy.
MASTER_SLOT = 1
HOST_SLOT = 5
GUEST_SLOT = 6
GUEST2_SLOT = 7     # the third player (--three; DarkestDungeon3, harness name "guest2")
GUEST3_SLOT = 8     # the fourth player (--four; DarkestDungeon4, harness name "guest3")
# Players 5-8 (--players N, 2026-12-06): DarkestDungeon5..8, "guest4".."guest7". Co-op slots
# 3, 4 and 0 were empty; slot 2 holds an old test campaign -- the session backs it up first.
EXTRA_SLOTS = {"guest4": 3, "guest5": 4, "guest6": 0, "guest7": 2}

# THE STARTING POINT A SESSION PLAYS FROM, kept outside the game's save folder
# so no menu ever lists it. Made with `coop.py seed` from a host standing in a
# corridor, NOT in a fight: a guest refuses to cold-join a battle from a save
# (the save is a stale snapshot of it), so a session seeded mid-fight ends with
# the guest parked on the loading screen until that fight is over.
SEED_DIR = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                        "testsaves", "seed")


def win64(install):
    return shotlib.win64(install)


def by_role():
    return shotlib.installs_by_role()


def install_for(role):
    d = by_role().get(role)
    if not d:
        raise SystemExit("no install has [coop] role=%s" % role)
    return d


def log_path(install):
    # The MOD's role names the log ("guest2" is a guest to the mod).
    # One started without a role ([diag] test_panel_role) writes the log of a game without one, until Join has it restart
    # itself: from then on it is a guest like any other (launch() puts the old guest log away first).
    with open(os.path.join(win64(install), "ddcoop.ini"), encoding="utf-8", errors="replace") as f:
        if any(l.strip() in ("test_panel_role=join", "test_panel_role=none") for l in f):
            joined = os.path.join(win64(install), "ddcoop-guest.log")
            return joined if os.path.exists(joined) else os.path.join(win64(install), "ddcoop.log")
    role = shotlib.mod_role_of(install) or shotlib.role_of(install)
    return os.path.join(win64(install), "ddcoop-%s.log" % role)


def mod_role(role):
    """The harness's names are host, guest and guest2; the mod knows host and guest."""
    return "guest" if role.startswith("guest") else role


# --- the player's own saves in Steam Cloud ---------------------------------

def cloud_state():
    """{file: md5} of the Steam Cloud folders of this game. Only ever read."""
    import glob
    import hashlib
    import winreg
    with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam") as k:
        steam = winreg.QueryValueEx(k, "SteamPath")[0]
    found = {}
    for p in glob.glob(os.path.join(steam, "userdata", "*", "262060", "remote", "**"), recursive=True):
        if os.path.isfile(p):
            with open(p, "rb") as f:
                found[os.path.normpath(p)] = hashlib.md5(f.read()).hexdigest()
    return found


CLOUD_KEPT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "research", "cloud_state.json")


def check_cloud(when):
    """Before and after every start of a game: nothing in Steam Cloud has changed since the last look. A change stops
    everything, and no game starts again until a person has looked and deleted research\\cloud_state.json."""
    import json
    now = cloud_state()
    if os.path.exists(CLOUD_KEPT):
        with open(CLOUD_KEPT, encoding="utf-8") as f:
            kept = json.load(f)
        bad = sorted(p for p in set(kept) | set(now) if kept.get(p) != now.get(p))
        if bad:
            raise SystemExit("STEAM CLOUD SAVES CHANGED (%s): %s" % (when, "; ".join(bad[:8])))
        return
    os.makedirs(os.path.dirname(CLOUD_KEPT), exist_ok=True)
    with open(CLOUD_KEPT, "w", encoding="utf-8") as f:
        json.dump(now, f)


# --- ini ------------------------------------------------------------------

def ini_set(install, section, **pairs):
    ini = os.path.join(win64(install), "ddcoop.ini")
    args = [sys.executable, os.path.join(os.path.dirname(__file__), "ini_set.py"),
            ini, section] + ["%s=%s" % kv for kv in pairs.items()]
    subprocess.run(args, check=True, stdout=subprocess.DEVNULL)


def kept_players(role="host", **pairs):
    """The host's [players] lines (player_places.h) as a dict; with arguments, they are replaced
    by exactly these. Only while that game is closed."""
    ini = os.path.join(win64(install_for(role)), "ddcoop.ini")
    text = open(ini, encoding="utf-8", errors="replace").read()
    m = re.search(r"^\[players\]\n(.*?)(?=^\[|\Z)", text, re.M | re.S)
    now = dict(l.split("=", 1) for l in (m.group(1) if m else "").splitlines() if "=" in l)
    if pairs:
        pairs = {k: v for k, v in pairs.items() if v is not None}
        rest = (text[:m.start()] + text[m.end():] if m else text).rstrip() + "\n"
        if pairs:
            rest += "\n[players]\n" + "".join("%s=%s\n" % kv for kv in pairs.items())
        open(ini, "w", encoding="utf-8").write(rest)
    return now


def profile_dir(n):
    return os.path.join(COOP_ROOT, "profile_%d" % n)


def remove_writable(path):
    os.chmod(path, stat.S_IWRITE | stat.S_IREAD)
    os.remove(path)


def copy_writable(src, dst):
    """copy2 carries the master's read-only bit onto the copy, and a sandbox the
    game cannot save into -- or the next session cannot replace -- is no sandbox."""
    shutil.copy2(src, dst)
    os.chmod(dst, stat.S_IWRITE | stat.S_IREAD)


def check_save_set(src):
    names = [n for n in os.listdir(src) if n.endswith(".json")] if os.path.isdir(src) else []
    if not names:
        raise SystemExit("no campaign in %s" % src)
    for n in names:
        with open(os.path.join(src, n), "rb") as f:
            head = f.read(4)
        if not (head[:4] == b"\x01\xb1\x00\x00" or head[:1] == b"{"):
            raise SystemExit("%s looks damaged -- not copying a torn save" % n)
    return names


def copy_save_set(src, dst):
    names = check_save_set(src)
    os.makedirs(dst, exist_ok=True)
    for n in os.listdir(dst):
        if n.endswith(".json"):
            remove_writable(os.path.join(dst, n))
    for n in names:
        copy_writable(os.path.join(src, n), os.path.join(dst, n))
    return len(names)


def seed_from(slot=HOST_SLOT):
    """Keep the campaign in `slot` as the start point for every later session."""
    if running():
        raise SystemExit("stop the games first (`coop.py kill`) -- a save being "
                         "written while it is copied half-loads")
    n = copy_save_set(profile_dir(slot), SEED_DIR)
    print("seed: profile_%d -> %s (%d files)" % (slot, SEED_DIR, n))


def sandbox(master=MASTER_SLOT, into=HOST_SLOT):
    """Copy the master campaign into the scratch slot the host will play.

    Refuses to copy a damaged save: Darkest writes ~17 files per save with no
    locking, and a set caught mid-write half-loads. Every save file starts
    01 B1 00 00 (DSON) or '{' (plain JSON), so a truncated one is visible
    without parsing anything."""
    if into == master:
        raise SystemExit("the sandbox must not be the master profile")
    src, dst = profile_dir(master), profile_dir(into)
    names = [n for n in os.listdir(src) if n.endswith(".json")] if os.path.isdir(src) else []
    if not names:
        raise SystemExit("no campaign in %s" % src)
    for n in names:
        with open(os.path.join(src, n), "rb") as f:
            head = f.read(4)
        if not (head[:4] == b"\x01\xb1\x00\x00" or head[:1] == b"{"):
            raise SystemExit("%s looks damaged -- not copying a torn save" % n)

    os.makedirs(dst, exist_ok=True)
    for n in os.listdir(dst):
        if n.endswith(".json"):
            remove_writable(os.path.join(dst, n))
    for n in names:
        copy_writable(os.path.join(src, n), os.path.join(dst, n))
    print("sandbox: profile_%d -> profile_%d (%d files); the master is not opened"
          % (master, into, len(names)))
    return into


def protect_master(on=True, master=MASTER_SLOT):
    """Make the master campaign read-only while a test session is running.

    Belt as well as braces. The sandbox copy means the automation SHOULD never
    open the master, but "should" is doing a lot of work there: the save list in
    the front end is clicked by coordinate, and a list that reorders would have
    a run playing the campaign it was supposed to protect. Read-only files the
    game cannot write are a guarantee rather than an intention."""
    d = profile_dir(master)
    if not os.path.isdir(d):
        return
    flag = "+R" if on else "-R"
    for n in os.listdir(d):
        if n.endswith(".json"):
            subprocess.run(["attrib", flag, os.path.join(d, n)], check=False,
                           stdout=subprocess.DEVNULL)
    print("master profile_%d is now %s" % (master, "READ-ONLY" if on else "writable"))


# --- processes ------------------------------------------------------------

def running():
    """[(pid, exe path)] for every Darkest.exe, path included.

    The path matters: killing by pid alone once left one of the two installs
    running and the next test ran against a session nobody had accounted for.

    NOT THE PLAYER'S OWN GAME (2026-12-29): tests run beside it on the hidden desktop.
    A game in the main install is a test game only with launch()'s arguments."""
    out = subprocess.run(
        ["powershell", "-NoProfile", "-Command",
         "Get-CimInstance Win32_Process -Filter \"Name='Darkest.exe'\" | "
         "ForEach-Object { \"$($_.ProcessId)|$($_.ExecutablePath)|$($_.CommandLine)\" }"],
        capture_output=True, text=True).stdout
    return [(pid, path) for pid, path, cmd in _parse_running(out) if _is_test_game(path, cmd)]


def _parse_running(out):
    for line in out.splitlines():
        if line.count("|") >= 2:
            pid, path, cmd = line.split("|", 2)
            yield int(pid), path.strip(), cmd


def _is_test_game(path, cmd):
    main = os.path.normcase(os.path.join(win64(rig.GAME), "Darkest.exe"))
    if path and os.path.normcase(path) != main:
        return True                     # a clone: only the tools start those
    return "-nomusic" in cmd and "-skipfeflowintro" in cmd


def stop_other_sessions():
    """Stop every OTHER `coop.py session` still running, before its games go.

    2026-12-09 hand test: a session that failed ("wrong password") was relaunched
    while the first harness was still waiting for its guest to connect. The new
    session's guest wrote the line it was waiting for, so the old harness carried
    on and launched a second Monsters player -- "Player 4" in a 3-player game.
    Killing the games never stopped the harness that started them."""
    out = subprocess.run(
        ["powershell", "-NoProfile", "-Command",
         "Get-CimInstance Win32_Process -Filter \"Name LIKE 'python%'\" | "
         "ForEach-Object { \"$($_.ProcessId)|$($_.CommandLine)\" }"],
        capture_output=True, text=True).stdout
    me = os.getpid()
    for line in out.splitlines():
        pid, _, cmd = line.partition("|")
        if not pid.strip().isdigit() or int(pid) == me:
            continue
        # THIS repository's coop.py only: other projects on the PC may run test
        # harnesses of their own, never ours to stop.
        if os.path.abspath(__file__).lower() in cmd.lower().replace("/", "\\") and \
                " session" in cmd:
            print("stopping an older coop.py session (pid %s)" % pid)
            subprocess.run(["powershell", "-NoProfile", "-Command",
                            "Stop-Process -Id %d -Force" % int(pid)], check=False)


def kill_all(role=None):
    """Kill every Darkest, or only the one belonging to `role`.

    BY PATH, never by pid alone. Killing a bare list of pids once left one of
    the two installs running, and the next test ran against a session nobody
    had accounted for. Killing only one side matters too: launching the guest
    used to stop the host that had just been driven into a dungeon."""
    want = os.path.join(win64(install_for(role)), "Darkest.exe").lower() if role else None
    if role is None:
        stop_other_sessions()   # first: a harness left running relaunches games
    killed = 0
    for pid, path in running():
        if want and path.lower() != want:
            continue
        print("killing %d  %s" % (pid, path))
        subprocess.run(["powershell", "-NoProfile", "-Command",
                        "Stop-Process -Id %d -Force" % pid], check=False)
        killed += 1
    # Until they are really gone: on a busy PC a killed game can take many seconds to go, and it keeps its log open.
    # A session started over it read the old game's log as its own (2027-01-01).
    gone_by = time.time() + 120
    while killed and time.time() < gone_by and [p for p in running() if not want or p[1].lower() == want]:
        time.sleep(0.5)
    if killed:
        time.sleep(0.5)
    if role is None:
        for r in shotlib.installs_by_role():      # a later start must not be silent by accident
            ini = os.path.join(win64(install_for(r)), "ddcoop.ini")
            if os.path.exists(ini) and "mute=1" in open(ini, encoding="utf-8", errors="replace").read():
                ini_set(install_for(r), "diag", mute=0)
    left = [p for p in running() if not want or p[1].lower() == want]
    if left:
        print("STILL RUNNING: %s" % left)
    elif role is None:
        check_cloud("after the games were closed")
    return len(left)


def start_hidden(flags):
    """Automated games go to the hidden desktop; one a person plays (--hand, manual3.py)
    stays visible with sound. DD_TEST_DESKTOP=visible shows automated ones too."""
    person = "0" in (str(flags.get("background_window", 1)), str(flags.get("remote_input", 1)))
    return not person and os.environ.get("DD_TEST_DESKTOP", "hidden") != "visible"


def launch(role, slot, extra=None, flags_override=None):
    """Start one side, pointed at one co-op slot.

    THE SLOT IS CHOSEN BY NUMBER, not by clicking the save list.
    [diag] host_autoload makes the host load the slot it is told; the guest is
    given its own. The alternative -- clicking the first row of the save list at
    a fixed coordinate -- loaded the wrong campaign entirely, because the list
    is ordered by the game and nothing in a screenshot says which slot a row
    is. A run must never be one reordered list away from playing the save it
    was supposed to be protecting.

    auto_heroes is FORCED OFF here. It is not "our" AI at all: it sets the
    engine's own autobattle flag, and the engine's autobattle plays badly enough
    to lose heroes in a fight a person would win."""
    install = install_for(role)
    # THE PLAYER'S OWN SAVES IN STEAM CLOUD ARE OFF LIMITS. A build without this guard can list them in its menu on a slow
    # start (1.6.0 and before): it is never started here.
    with open(os.path.join(win64(install), "dbghelp.dll"), "rb") as f:
        if b"STEAM SAVES GUARD" not in f.read():
            raise SystemExit("%s: this build has no guard for the player's own Steam saves -- not started" % install)
    check_cloud("before %s starts" % role)
    flags = dict(DEV_FLAGS)
    flags["auto_heroes"] = 0
    flags["test_panel_role"] = ""
    flags["host_autoload"] = 1 if role == "host" else 0
    # Our own hero AI (hero_ai.cpp) plays whichever heroes each side has the
    # seat for; a guest seated on the monsters answers its monster turns
    # itself, so a fight runs start to finish by itself either way.
    flags["hero_ai"] = 1
    flags["auto_monsters"] = 1 if mod_role(role) == "guest" else 0
    flags.update(flags_override or {})
    # On the hidden desktop the game is muted too (Windows' per-program volume, mute.cpp);
    # a visible or hand-test start keeps its sound.
    hidden = start_hidden(flags)
    flags["mute"] = 1 if hidden else 0
    ini_set(install, "diag", **flags)
    # The host's password, fresh each start: a test that joins with a wrong one leaves it in
    # the ini, and the next session was turned away (2026-12-29).
    if mod_role(role) == "guest":
        with open(os.path.join(win64(install_for("host")), "ddcoop.ini"), encoding="utf-8", errors="replace") as f:
            for line in f:
                if line.startswith("password="):
                    ini_set(install, "net", password=line.split("=", 1)[1].strip())
    # The log-sharing question is a person's to answer; automated games say yes. DD_TEST_SHARE_<ROLE>=-1
    # leaves it unanswered (0: no), to test the question itself.
    if not "0" in (str(flags.get("background_window", 1)), str(flags.get("remote_input", 1))):
        ini_set(install, "log", share=os.environ.get("DD_TEST_SHARE_" + role.upper(), "1"))

    exe = os.path.join(win64(install), "Darkest.exe")
    # DD_TEST_SIZE_HOST / _GUEST = "W,H": another window shape for that side
    # (the Hamlet mirror must work across different window shapes).
    size = os.environ.get("DD_TEST_SIZE_" + role.upper(), "1280,720").split(",")
    argv = [exe, "-size", size[0], size[1], "-nomusic",
            "-skipfeflowintro",
            "-skiptutorial"]                 # the tutorial dungeon re-enables them
    argv += extra or []

    # DD_TEST_LANG_HOST / _GUEST / _GUEST2 / _GUEST3 = "french" etc.: that side's
    # game language (2026-11-12: players in different languages). The game's own
    # developer flag -start_language (same parser as -firstroombattle); the shared
    # Documents\Darkest\persist.options.json is left alone.
    lang = os.environ.get("DD_TEST_LANG_" + role.upper())
    if lang:
        argv += ["-start_language", lang]

    # DD_TEST_FOLDER_<ROLE>: a link to that install under another name; the game starts through it.
    link = os.environ.get("DD_TEST_FOLDER_" + role.upper())
    if link:
        argv[0] = os.path.join(win64(link), "Darkest.exe")

    env = dict(os.environ)
    # DD_TEST_DOCUMENTS_<ROLE>: that game's Documents folder (a player's PC with another name).
    docs = env.pop("DD_TEST_DOCUMENTS_" + role.upper(), None)
    if docs:
        env["DD_TEST_DOCUMENTS"] = docs
    env["DD_COOP_ROLE"] = mod_role(role)
    # [diag] test_panel_role: that player starts the game without a role and presses the panel's button.
    if flags.get("test_panel_role") in ("join", "none"):
        del env["DD_COOP_ROLE"]
        env["DD_COOP_SECOND_INSTANCE"] = "1"
        ini_set(install, "coop", role="", harness_seat=role)
    else:
        # A test that presses Join or Host leaves its role in the ini, and log_path() goes by it: with the host's ini
        # saying "guest", every later run watched a log that is not there and never answered the continue screen.
        ini_set(install, "coop", role=mod_role(role), harness_seat=role)
    # Per-process, so neither side can pick up the other's slot from an ini.
    env["DD_COOP_HOST_PROFILE" if role == "host" else "DD_COOP_GUEST_PROFILE"] = str(slot)

    old = [log_path(install)]            # rotate, so "wait" cannot match last run
    if "DD_COOP_ROLE" not in env:
        old = [os.path.join(win64(install), n) for n in ("ddcoop.log", "ddcoop-guest.log")]
    for lp in old:
        try:
            if os.path.exists(lp):
                os.replace(lp, lp + ".prev")
        except OSError as e:
            raise SystemExit("%s: the last run's log is still in use, so that game is not closed yet (%s)" % (install, e))
    if hidden:
        p = _start_hidden(argv, install, env)
        where = "  (hidden desktop)"
    else:
        p = subprocess.Popen(argv, cwd=install, env=env)
        where = ""
    print("%s: pid %d  slot %d  %s%s" % (role, p.pid, slot, install, where))
    return p


# --- the hidden desktop ---------------------------------------------------
#
# Test games on their own Windows desktop ("DDCoopTests"). Nothing there can take the keyboard or come in front of what the developer
# is doing; the mod's scripted input goes into the game itself, never through the real
# mouse. Off for hand tests (a person has to see the game).

HIDDEN_DESKTOP = "DDCoopTests"


class _Started:
    """What launch() returns either way: the pid (all the callers use)."""
    def __init__(self, pid):
        self.pid = pid


def _start_hidden(argv, cwd, env):
    import ctypes
    from ctypes import wintypes as w
    k32, u32 = ctypes.WinDLL("kernel32", use_last_error=True), ctypes.WinDLL("user32", use_last_error=True)

    class SI(ctypes.Structure):
        _fields_ = [("cb", w.DWORD), ("lpReserved", w.LPWSTR), ("lpDesktop", w.LPWSTR),
                    ("lpTitle", w.LPWSTR), ("dwX", w.DWORD), ("dwY", w.DWORD), ("dwXSize", w.DWORD),
                    ("dwYSize", w.DWORD), ("dwXCountChars", w.DWORD), ("dwYCountChars", w.DWORD),
                    ("dwFillAttribute", w.DWORD), ("dwFlags", w.DWORD), ("wShowWindow", w.WORD),
                    ("cbReserved2", w.WORD), ("lpReserved2", ctypes.c_void_p), ("hStdInput", w.HANDLE),
                    ("hStdOutput", w.HANDLE), ("hStdError", w.HANDLE)]

    class PI(ctypes.Structure):
        _fields_ = [("hProcess", w.HANDLE), ("hThread", w.HANDLE), ("dwProcessId", w.DWORD),
                    ("dwThreadId", w.DWORD)]

    u32.CreateDesktopW.restype = w.HANDLE
    desk = u32.CreateDesktopW(HIDDEN_DESKTOP, None, None, 0, 0x10000000, None)   # GENERIC_ALL
    if not desk:
        raise OSError("CreateDesktop failed (%d)" % ctypes.get_last_error())
    si = SI()
    si.cb = ctypes.sizeof(SI)
    si.lpDesktop = "WinSta0\\" + HIDDEN_DESKTOP
    pi = PI()
    cmd = subprocess.list2cmdline(argv)
    block = "".join("%s=%s\0" % kv for kv in env.items()) + "\0"
    CREATE_UNICODE_ENVIRONMENT, BELOW_NORMAL = 0x400, 0x4000     # the person at this PC comes first
    ok = k32.CreateProcessW(None, ctypes.create_unicode_buffer(cmd), None, None, False,
                            CREATE_UNICODE_ENVIRONMENT | BELOW_NORMAL, ctypes.create_unicode_buffer(block), cwd,
                            ctypes.byref(si), ctypes.byref(pi))
    if not ok:
        raise OSError("CreateProcess failed (%d)" % ctypes.get_last_error())
    # THE GAME GETS ITS OWN HANDLE TO THE DESKTOP, which keeps the desktop there for as long as it runs. Closing ours
    # after 0.3 s instead left a game that starts slowly (a busy PC) without one: it ended with C0000142 and wrote no
    # log (2027-01-01).
    k32.GetCurrentProcess.restype = w.HANDLE
    theirs = w.HANDLE()
    kept = k32.DuplicateHandle(w.HANDLE(k32.GetCurrentProcess()), w.HANDLE(desk), w.HANDLE(pi.hProcess),
                               ctypes.byref(theirs), 0, False, 2)   # DUPLICATE_SAME_ACCESS
    why = ctypes.get_last_error()
    if not kept:
        k32.TerminateProcess(w.HANDLE(pi.hProcess), 1)
    k32.CloseHandle(w.HANDLE(pi.hThread))
    k32.CloseHandle(w.HANDLE(pi.hProcess))
    u32.CloseDesktop(w.HANDLE(desk))
    if not kept:
        raise OSError("the game could not be given the hidden desktop (%d)" % why)
    return _Started(pi.dwProcessId)


# --- talking to a running game -------------------------------------------

def send(role, lines, timeout=120.0):
    """Queue input commands and wait for the game to finish sending them."""
    d = win64(install_for(role))
    done = os.path.join(d, "ddcoop-input.done")
    try:
        os.remove(done)
    except OSError:
        pass
    with open(os.path.join(d, "ddcoop-input.req"), "w") as f:
        f.write("\n".join(lines) + "\n")

    deadline = time.time() + timeout
    while time.time() < deadline:
        if os.path.exists(done):
            os.remove(done)
            return True
        time.sleep(0.1)
    return False


def wait_for(role, needle, timeout=90.0, poll=0.5):
    """Wait for a line in that side's log. Returns the line, or None."""
    path = log_path(install_for(role))
    seen = 0
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            with open(path, encoding="utf-8", errors="replace") as f:
                f.seek(seen)
                for line in f:
                    if needle.lower() in line.lower():
                        return line.rstrip()
                seen = f.tell()
        except OSError:
            pass
        time.sleep(poll)
    return None


def tail(role, n=12):
    try:
        with open(log_path(install_for(role)), encoding="utf-8", errors="replace") as f:
            return f.readlines()[-n:]
    except OSError:
        return []


def status():
    procs = {p: pid for pid, p in running()}
    for role, install in sorted(by_role().items()):
        exe = os.path.join(win64(install), "Darkest.exe")
        pid = procs.get(exe)
        print("%-6s %-46s %s" % (role, install, ("pid %d" % pid) if pid else "not running"))
        if pid:
            for line in tail(role, 4):
                print("       %s" % line.rstrip())



# --- reading where a side has got to --------------------------------------

# What the front end looks like at 1280x720. Two clicks, and both are on things
# that do not move: the Campaign button and the first save row.
CAMPAIGN_BUTTON = (640, 630)
FIRST_SAVE_ROW = (594, 610)

STATE_LINE = "game state "


def current_state(role):
    """The last game state that side reported, or None.

    States worth knowing: 23 front end, 25 the "Press [SPACE] or [CLICK] to
    Continue" screen, 6/7 in a raid."""
    last = None
    try:
        with open(log_path(install_for(role)), encoding="utf-8", errors="replace") as f:
            for line in f:
                if STATE_LINE in line and "->" in line:
                    last = line
    except OSError:
        return None
    if not last:
        return None
    try:
        after = last.split("->", 1)[1].strip()
        return int(after.split()[0])
    except (IndexError, ValueError):
        return None


def wait_state(role, states, timeout=120.0):
    """Wait until that side reports one of these states."""
    deadline = time.time() + timeout
    while time.time() < deadline:
        st = current_state(role)
        if st in states:
            return st
        time.sleep(0.5)
    return None


def unstick(role, tries=4):
    """Answer the "Press [SPACE] or [CLICK] to Continue" screen.

    It is its own game state (25), it waits forever, and it is the reason the
    old harness reported the host "hanging in as_loading_screen_wait" -- nothing
    was hanging, there was simply nobody there to press the key."""
    for _ in range(tries):
        if current_state(role) != 25:
            return True
        send(role, ["key space", "sleep 1200"], timeout=20)
    return current_state(role) != 25


def into_campaign(role, timeout=240.0):
    """Wait for that side to finish loading, answering the continue screen.

    Nothing is clicked: the host loads its slot by itself. The only thing
    standing between a load and the dungeon is the "Press [SPACE] or [CLICK] to
    Continue" screen, which is its own game state and waits forever. That screen
    is the whole of the "host hangs in as_loading_screen_wait" mystery in
    the notes -- nothing was hanging, there was simply nobody there to press a
    key."""
    deadline = time.time() + timeout
    while time.time() < deadline:
        st = current_state(role)
        if st == 25:
            send(role, ["key space", "sleep 1200"], timeout=20)
        elif st in (7, 8, 19):          # the raid, or the Hamlet (--seed hamlet)
            return True
        time.sleep(1.0)
    print("%s: never reached the raid (state %s)" % (role, current_state(role)))
    return False


# --- entry point ----------------------------------------------------------

def main(argv):
    if len(argv) < 2 or "--help" in argv or "-h" in argv:
        # Never a launch: "session --help" once started a whole automated session.
        print(__doc__)
        return 2
    cmd = argv[1]

    if cmd == "kill":
        rc = 1 if kill_all() else 0
        protect_master(False)
        return rc

    if cmd == "launch":
        only = None
        if "--only" in argv:
            only = argv[argv.index("--only") + 1]
        host_profile = HOST_SLOT
        guest_profile = GUEST_SLOT
        if "--host-profile" in argv:
            host_profile = int(argv[argv.index("--host-profile") + 1])
        if "--guest-profile" in argv:
            guest_profile = int(argv[argv.index("--guest-profile") + 1])
        if host_profile == guest_profile:
            raise SystemExit("host and guest must use different profiles -- "
                             "sharing one save directory has corrupted a save before")
        if "--fresh" in argv:
            sandbox(MASTER_SLOT, host_profile)
        kill_all(only)
        if only in (None, "host"):
            launch("host", host_profile)
        if only in (None, "guest"):
            if only is None:
                time.sleep(8)      # the host must be listening before the guest says hello
            launch("guest", guest_profile)
        return 0

    if cmd == "session":
        # From nothing running to two games standing in the same dungeon, with
        # a picture of each.
        #
        # ORDER MATTERS. Both games reach the front end FIRST, and only then
        # does the host load. The campaign reaches the guest as a side effect of
        # the host writing a save, so a host that is already in a dungeon (worse,
        # already in a fight) sends nothing and the guest sits at the menu.
        master = MASTER_SLOT
        if "--master" in argv:
            master = int(argv[argv.index("--master") + 1])
        if HOST_SLOT in (master, GUEST_SLOT) or GUEST_SLOT == master:
            raise SystemExit("the scratch slots must differ from the master")

        kill_all()
        kept_players(clear=None)         # nobody has a place: the guests are numbered as they are started
        # --seed <name>: start from Documents\Darkest\DDCoop\savepoints\<name> instead
        # of the Cove seed -- "hamlet" stands in the Hamlet with 50000 gold and 300 of
        # each heirloom (made 2026-10-22 for the Hamlet mirror tests).
        seed_dir = SEED_DIR
        # --setup <name>: build that test setup (tools\setups.py: a save point with values edited
        # in place, e.g. deathsdoor = the Cove party at 1 HP) and start from it like --seed.
        if "--setup" in argv:
            import setups
            argv = argv + ["--seed", setups.build(argv[argv.index("--setup") + 1])]
        if "--seed" in argv:
            name = argv[argv.index("--seed") + 1]
            seed_dir = os.path.join(os.environ["USERPROFILE"], "Documents", "Darkest", "DDCoop",
                                    "savepoints", name)
            if not os.path.isdir(seed_dir):   # the repository's copy (tools\setup_rig.py)
                seed_dir = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                                        "testsaves", "savepoints", name)
            if not os.path.isdir(seed_dir):
                raise SystemExit("no save point called %s (Documents\\Darkest\\DDCoop\\savepoints "
                                 "or testsaves\\savepoints)" % name)
        if os.path.isdir(seed_dir) and "--master" not in argv:
            n = copy_save_set(seed_dir, profile_dir(HOST_SLOT))
            print("sandbox: seed -> profile_%d (%d files)" % (HOST_SLOT, n))
        else:
            sandbox(master, HOST_SLOT)
        protect_master(True, master)

        # --game-args "-firstroombattle x ...": Darkest.exe developer flags
        # (research\dev_flags.md), passed IDENTICALLY to both games -- a rules
        # flag on one side only would part every fight by design.
        game_args = []
        if "--game-args" in argv:
            game_args = argv[argv.index("--game-args") + 1].split()
            print("both games get: %s" % " ".join(game_args))
        # --host-args "-startplotquest plot_color_of_madness_0": flags for the host
        # alone -- a way INTO a place (a quest, a map), which the guests then reach
        # by loading the host's campaign. Never a rules flag (see above).
        host_args = []
        if "--host-args" in argv:
            host_args = argv[argv.index("--host-args") + 1].split()
            print("the host also gets: %s" % " ".join(host_args))
        # --host-flags "k=v,k=v": [diag] overrides for the host only, e.g.
        # "hero_ai=0,auto_heroes=1" for a long, badly played fight (stress, deaths).
        host_flags = {}
        # --hand: a person plays. launch() switches on the hero AI everywhere and the
        # monster AI on every guest, which a hand test must not have.
        hand = "--hand" in argv
        if hand:
            # ...nor the automated runs' helpers, which cove_full.py leaves in the
            # host's ini: a person takes their own loot (2026-11-13).
            host_flags.update({"hero_ai": 0, "test_take_loot": 0, "background_window": 0})
        if "--host-flags" in argv:
            for pair in argv[argv.index("--host-flags") + 1].split(","):
                k, v = pair.split("=", 1)
                host_flags[k.strip()] = v.strip()
        # --pvp: the host seats the monsters with the guest (PvP). Otherwise the
        # game plays them and the two players share the heroes (co-op).
        # teams (seats.h): "HM" = host on Heroes, Player 2 on Monsters.
        # --teams XYZ sets the layout outright (H/M/S per player, host first).
        teams = argv[argv.index("--teams") + 1] if "--teams" in argv else (
            "HM" if "--pvp" in argv else "HH")
        ini_set(install_for("host"), "coop", teams=teams)
        print("teams: %s (monsters: %s)" % (teams, "players" if "M" in teams[1:].upper()
                                            else "the game (co-op)"))
        launch("host", HOST_SLOT, extra=game_args + host_args, flags_override=host_flags)
        if not wait_for("host", "remote input ON", timeout=180):
            print("host: never finished starting up")
            return 1

        # --guest-plays: the guest commands its monsters from the panel instead of
        # the engine playing them, so the player-control path (questions, the
        # watchdog, answers crossing the wire) is what gets exercised.
        # panel_autoplay answers each question through the panel's own functions
        # (monster_panel.cpp) -- no scripted clicks.
        guest_flags = ({"auto_monsters": 0, "panel_autoplay": 1} if "--guest-plays" in argv
                       else {"panel_autoplay": 0})
        if hand:
            guest_flags.update({"hero_ai": 0, "auto_monsters": 0, "panel_autoplay": 0,
                                "background_window": 0})
        # --guest-flags "k=v,k=v": [diag] overrides for every guest (e.g.
        # "fight_item=holy_water"). They stay in those inis: clear them afterwards.
        if "--guest-flags" in argv:
            for pair in argv[argv.index("--guest-flags") + 1].split(","):
                k, v = pair.split("=", 1)
                guest_flags[k.strip()] = v.strip()
        # --first-guest-flags "k=v,k=v": the same, for the FIRST guest only; the
        # other guests get each of those keys as 0 (one player reloads, the rest wait).
        first_flags = dict(guest_flags)
        if "--first-guest-flags" in argv:
            for pair in argv[argv.index("--first-guest-flags") + 1].split(","):
                k, v = pair.split("=", 1)
                first_flags[k.strip()] = v.strip()
                guest_flags[k.strip()] = "0"
        launch("guest", GUEST_SLOT, extra=game_args, flags_override=first_flags)
        if not wait_for("guest", "net: the host accepted the password", timeout=240):
            print("guest: never connected")
            return 1
        print("guest: connected")

        # --three: a THIRD player (DarkestDungeon3, "guest2") joins too.
        # --four: and a FOURTH (DarkestDungeon4, "guest3").
        players = int(argv[argv.index("--players") + 1]) if "--players" in argv else 0
        four = "--four" in argv or players >= 4
        three = "--three" in argv or four or players >= 3
        extra_guests = (["guest2"] if three else []) + (["guest3"] if four else [])
        extra_guests += ["guest%d" % n for n in range(4, max(players, 4))]
        slots = {"guest2": GUEST2_SLOT, "guest3": GUEST3_SLOT}
        slots.update(EXTRA_SLOTS)
        if "guest7" in extra_guests:
            keep = os.path.join(COOP_ROOT, "profile_2")
            bak = os.path.join(COOP_ROOT, "profile_2.before-8-player-tests")
            if os.path.isdir(keep) and not os.path.isdir(bak):
                shutil.copytree(keep, bak)
                print("slot 2 backed up to %s" % bak)
        for g in extra_guests:
            slot = slots[g]
            if g not in by_role():
                print("%s: no install has [coop] harness_seat=%s -- run "
                      "tools\\Link-P2Install.ps1 -Target <its install> and set it" % (g, g))
                return 1
            # --guest2-flags "k=v,...": that player only (qt.py: the Monsters player's
            # test switches, without touching the first guest's ini).
            gf = dict(guest_flags)
            opt = "--%s-flags" % g
            if opt in argv:
                for pair in argv[argv.index(opt) + 1].split(","):
                    k, v = pair.split("=", 1)
                    gf[k.strip()] = v.strip()
            launch(g, slot, extra=game_args, flags_override=gf)
            if not wait_for(g, "net: the host accepted the password", timeout=240):
                print("%s: never connected" % g)
                return 1
            print("%s: connected" % g)

        if not into_campaign("host"):
            return 1
        print("host: in the raid")

        for g in ["guest"] + extra_guests:
            if not into_campaign(g, timeout=300):
                print("%s: did not get in -- see the log" % g)
            else:
                print("%s: in the raid" % g)

        if "--no-shot" in argv:     # quick tests (qt.py): straight on, no screenshots
            print("session ready")
            return 0
        time.sleep(6)
        rc = shotlib.main([argv[0]])
        print("(the master stays read-only until `coop.py kill`)")
        return rc

    if cmd == "seed":
        seed_from(int(argv[2]) if len(argv) > 2 else HOST_SLOT)
        return 0

    if cmd == "status":
        status()
        return 0

    if cmd == "do":
        role = argv[2]
        ok = send(role, argv[3:])
        print("%s: %s" % (role, "sent" if ok else "TIMED OUT -- is remote_input on?"))
        return 0 if ok else 1

    if cmd == "shot":
        return shotlib.main([argv[0]] + argv[2:])

    if cmd == "wait":
        role, needle = argv[2], argv[3]
        timeout = 90.0
        if "--timeout" in argv:
            timeout = float(argv[argv.index("--timeout") + 1])
        line = wait_for(role, needle, timeout)
        print(line if line else "%s: never said %r within %gs" % (role, needle, timeout))
        return 0 if line else 1

    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
