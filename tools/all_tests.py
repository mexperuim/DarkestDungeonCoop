"""Every test behind one command, and one table of what came out.

    python tools\\all_tests.py quick              code only, no game (seconds): after every change
    python tools\\all_tests.py short              ... and a few runs in the game: after every build
    python tools\\all_tests.py release            what a release needs, a whole Cove expedition included
    python tools\\all_tests.py full               everything (hours): before a bigger release
    python tools\\all_tests.py fight held         only these
    python tools\\all_tests.py late_surprise --old C:\\old\\dbghelp.dll
                                                 with another build in the test installs; a new test must FAIL there
    ... --list                                   what there is, and how long it takes
    ... --before "bash wait.sh"                  run this before each test (another program needs the PC)

A test that fails runs once more. Passing then makes it UNSTEADY, not passed: find out why, repair it or
take it out.

ANY DESYNC CHECK THAT FIRES, in any game of any test, makes the result DESYNC, also when the mod mended it,
the test's own goal was met or a second try was clean (the user's rule, 2026-12-31). Each one needs its cause
found; no release while one is unexplained. tools\\desync_scan.py says what counts. The logs of every game
that ran, restarted ones too, are kept beside the table. The table is research\\all_tests\\<date>_<time>\\table.md, the full output is beside it.
"""
import glob
import hashlib
import os
import shutil
import subprocess
import sys
import threading
import time
import winreg

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import desync_scan  # noqa: E402
import qt  # noqa: E402
import rig  # noqa: E402

HERE, DEV = os.path.dirname(os.path.abspath(__file__)), os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PY = sys.executable
Q, S, R, F = "quick", "short", "release", "full"        # each set holds the ones before it
SETS = (Q, S, R, F)

# name: (first set it is in, minutes, command)
TESTS = {
    "source": (Q, 0, ["check_source.py"]),
    "zip_files": (Q, 0, ["check_release_files.py"]),
    "checker": (Q, 0, ["check_fight_test.py"]),
    "desync_checker": (Q, 0, ["desync_scan_test.py"]),
}


# A test that parts the games on purpose: the kinds of trigger it must cause, each of them, and no other.
ON_PURPOSE = {"wrong_lineup": ("monster list differs", "other monsters", "save loaded in mid-fight"),
              "reload_in_fight": ("save loaded in mid-fight",),
              "reload_later": ("save loaded in mid-fight",),
              "reload_after_death": ("save loaded in mid-fight",),
              "spoiled_reload": ("save loaded in mid-fight", "units differs", "loaded fight differs"),
              "stuck_loading": ("save loaded in mid-fight", "left out of step"),
              "late_loading": ("save loaded in mid-fight", "left out of step", "old fight loaded"),
              "save_while_loading": ("mods not loaded",),
              "lost_mods": ("mods not loaded",),
              "lost_mods_twice": ("mods not loaded", "loaded mods differs")}


def add(tool, first, minutes, *names, prefix=""):
    for n in names:
        TESTS[prefix + n] = (first, minutes, [tool, n])


add("qt.py", S, 4, "stress95", "late_surprise")
add("open_items_test.py", S, 3, "heldkey")
add("qt.py", R, 4, "fight", "break_at_fight", "deathsdoor", "move_refused", "foreign_move", "lag300",
    "reload_in_fight", "reload_later", "reload_after_death", "spoiled_reload", "wrong_lineup", "old_mods", "panel_join", "join_in_campaign", "save_while_loading", "stuck_loading", "late_loading",
    "quit_on_turn", "lost_mods", "lost_mods_twice")
add("qt.py", R, 8, "hero_move")
add("qt.py", R, 1, "shared_logs", "embark", "embark_behind", "item_outside", "steam_invite", "invite_direct")
add("prop_test.py", R, 3, "hand", "hostopen", "afflict", prefix="prop_")
add("camp_test.py", R, 6, "camp", "drop", "ambush", prefix="camp_")
TESTS["steam_list"] = (S, 1, ["steam_list_test.py"])
TESTS["old_version"] = (R, 2, ["old_version_test.py"])
TESTS["leave"] = (R, 8, ["leave_test.py"])
TESTS["return"] = (R, 12, ["return_test.py"])
TESTS["cannot_save"] = (R, 8, ["cannot_save_test.py"])
TESTS["update"] = (R, 3, ["update_test.py"])
TESTS["cove"] = (R, 40, ["cove_full.py"])
add("open_items_test.py", F, 3, "costly", "window", "lootwalk", "held", "heldmouse", "hunger", "obstacle")
add("open_items_test.py", F, 6, "event")
add("prop_test.py", F, 3, "pack", "item", "both", "gone", "disarm", "loot", "crate", "mixed", "badasks", "trapboth",
    "lootopen", "trinket", "shovel", prefix="prop_")
add("camp_test.py", F, 6, "fightgone", "four", "late", "off", prefix="camp_")
add("qt.py", F, 4, *[t.name for t in qt.TESTS if t.name not in TESTS])


def test_installs():
    """The host and up to three guests the tests start (DarkestDungeon2..5), never the player's own."""
    return [d for d in (os.path.join(rig.COMMON, n, "_windows", "win64") for n in qt.DEV_INSTALLS[:4])
            if os.path.exists(os.path.join(d, "dbghelp.dll"))]


class LogKeeper(threading.Thread):
    """Follows the logs of all test installs while a test runs. Every start of a game empties its log; each
    one is kept as its own file: <session>\\<host|guest|guest2...>.log, a new session with each host."""

    def __init__(self, folder):
        super().__init__(daemon=True)
        self.folder, self.done, self.at, self.session = folder, threading.Event(), {}, 0
        self.files = []
        for n in qt.DEV_INSTALLS:
            w = os.path.join(rig.COMMON, n, "_windows", "win64")
            who = "host" if n == "DarkestDungeon2" else {"DarkestDungeon4": "guest", "DarkestDungeon3": "guest2"}.get(n, "guest_" + n[-1])
            for role in ("host", "guest"):
                self.files.append((os.path.join(w, "ddcoop-%s.log" % role), who if role == "guest" or who == "host" else who + "_as_host", role))
            self.files.append((os.path.join(rig.COMMON, n, "app.log"), "app_" + who, "app"))
        for path, _, _ in self.files:           # what is there now is from an earlier test
            self.at[path] = [self.head(path), os.path.getsize(path) if os.path.exists(path) else 0, None]

    @staticmethod
    def head(path):
        try:
            with open(path, "rb") as f:
                return f.read(80)
        except OSError:
            return b""

    def look(self):
        for path, who, role in self.files:
            head, size = self.head(path), os.path.getsize(path) if os.path.exists(path) else 0
            old = self.at[path]
            if size and (head != old[0] or size < old[1]):          # a game has started
                if role == "host" or not self.session:
                    self.session += 1
                os.makedirs(os.path.join(self.folder, "%02d" % self.session), exist_ok=True)
                name, n = os.path.join(self.folder, "%02d" % self.session, who), 2
                while os.path.exists(name + ".log"):
                    name, n = os.path.join(self.folder, "%02d" % self.session, "%s_again%d" % (who, n)), n + 1
                old[:] = [head, 0, name + ".log"]
            if old[2] and size > old[1]:
                try:
                    with open(path, "rb") as f, open(old[2], "ab") as out:
                        f.seek(old[1])
                        data = f.read()
                        out.write(data)
                    old[1] += len(data)
                except OSError:
                    pass
                old[0] = head

    def run(self):
        while not self.done.wait(0.4):
            self.look()

    def finish(self):
        self.done.set()
        self.join()
        self.look()
        return self.folder


def desyncs(name, folder):
    """What fired in the logs of a test: [(kind, how many, "game time line: text")], and the routine counts."""
    found, routine, meant = [], {}, set()
    for session in sorted(os.listdir(folder)) if os.path.isdir(folder) else []:
        f, r = desync_scan.session(os.path.join(folder, session))
        for k, n in r.items():
            routine[k] = routine.get(k, 0) + n
        for kind, (n, x) in desync_scan.summary(f).items():
            if kind in ON_PURPOSE.get(name, ()):
                meant.add(kind)
            else:
                found.append((kind, n, "%s\\%s.log %s line %d: %s" % (session, x[0], x[2], x[3], x[4])))
    for kind in ON_PURPOSE.get(name, ()):
        if kind not in meant:
            found.append(("did not fire: " + kind, 1, "this test plants it, and no check saw it"))
    return found, routine


def md5(path):
    return hashlib.md5(open(path, "rb").read()).hexdigest()


def own_saves():
    """Every campaign on this PC that no test may change: the player's own, hosted or not, in Steam's storage or not,
    and the copies of games joined. Left out: the slots the tests play in. {file: md5}"""
    docs = os.path.join(os.path.expanduser("~"), "Documents", "Darkest")
    steam = os.path.join(os.path.dirname(os.path.dirname(rig.COMMON)), "userdata")
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam") as k:
            steam = os.path.join(winreg.QueryValueEx(k, "SteamPath")[0], "userdata")
    except OSError:
        pass
    found = {}
    for pattern in (os.path.join(docs, "profile_*", "*"), os.path.join(docs, "DDCoop", "profile_*", "*"),
                    os.path.join(docs, "DDCoop", "joined", "*", "profile_*", "*"), os.path.join(steam, "*", "262060", "remote", "**")):
        for p in glob.glob(pattern, recursive=True):
            slot = os.path.basename(os.path.dirname(p))
            played = slot in ("profile_6", "profile_7", "profile_8") if "joined" in p else slot == "profile_5" and "DDCoop" in p
            if os.path.isfile(p) and not played:
                found[p] = md5(p)
    return found


def changed_saves(before):
    now = own_saves()
    return sorted(p for p in set(before) | set(now) if before.get(p) != now.get(p))


def once(name, folder, attempt, before):
    if before and TESTS[name][0] != Q:
        subprocess.call(before, shell=True)
    t0, out = time.time(), os.path.join(folder, name + ("" if attempt == 1 else "_again") + ".txt")
    saves = own_saves() if TESTS[name][0] != Q else None
    keeper = LogKeeper(out[:-4] + "_logs") if TESTS[name][0] != Q else None
    if keeper:
        keeper.start()
    with open(out, "w", encoding="utf-8") as f:
        rc = subprocess.call([PY, os.path.join(HERE, TESTS[name][2][0])] + TESTS[name][2][1:], cwd=DEV, stdout=f, stderr=subprocess.STDOUT)
    fired, routine = desyncs(name, keeper.finish()) if keeper else ([], {})
    if saves is not None:
        bad = changed_saves(saves)
        if bad:
            fired.append(("A PLAYER'S OWN SAVE CHANGED", len(bad), "; ".join(os.path.relpath(p, os.path.expanduser("~")) for p in bad[:5])))
        else:
            routine["own save files compared, none changed"] = len(saves)
    if keeper and not os.path.isdir(keeper.folder):
        rc = rc or 1                                    # a test in the game without a single log proves nothing
    lines = open(out, encoding="utf-8", errors="replace").read().splitlines()
    skipped = rc == 0 and any(" SKIP " in x for x in lines)
    why = next((x.strip() for x in lines if x.lstrip().startswith(("WRONG", "FAIL")) or " FAIL " in x), lines[-1].strip() if lines else "")
    return "SKIPPED" if skipped else "PASS" if rc == 0 else "FAIL", (time.time() - t0) / 60, why, fired, routine


def run(names, before, old):
    folder = os.path.join(DEV, "research", "all_tests", time.strftime("%Y-%m-%d_%H%M%S"))
    os.makedirs(folder)
    installs = test_installs()
    builds = {md5(os.path.join(d, "dbghelp.dll")) for d in installs}
    if len(builds) != 1 and any(TESTS[n][0] != Q for n in names):
        raise SystemExit("the test installs hold different builds: copy one to all of them first")
    rows, fires, handed = [], [], {}

    def table():
        with open(os.path.join(folder, "table.md"), "w", encoding="utf-8") as f:
            count = {r: sum(x[1] == r for x in rows) for r in ("PASS", "DESYNC", "UNSTEADY", "FAIL", "NOT RUN", "SKIPPED")}
            f.write("# Tests, %s\n\nBuild %s, %d of %d run: %s\n\n| Test | Result | Minutes | What went wrong |\n| --- | --- | --- | --- |\n" % (
                time.strftime("%Y-%m-%d %H:%M"), "/".join(sorted(b[:8] for b in builds)) or "none", len(rows), len(names), ", ".join("%d %s" % (n, r) for r, n in count.items() if n)))
            for name, result, minutes, why in rows:
                f.write("| %s | %s | %.1f | %s |\n" % (name, result, minutes, "" if result == "PASS" else why.replace("|", "/")[:220]))
            silent = sum(x[2] for x in fires if x[1].startswith("did not fire"))
            f.write("\n## Desync checks that fired: %d; planted ones that stayed silent: %d\n\n" % (sum(x[2] for x in fires) - silent, silent))
            f.write("Each needs its cause. None may be open at a release.\n\n| Test | What | Times | First: game, time, log line | Cause |\n| --- | --- | --- | --- | --- |\n")
            for name, kind, n, where in fires:
                f.write("| %s | %s | %d | %s | **OPEN** |\n" % (name, kind, n, where.replace("|", "/")[:260]))
            f.write("\nThe host's values handed over by design, not counted above: %s\n" % (", ".join("%s %d" % x for x in sorted(handed.items())) or "none"))

    for name in names:
        result, minutes, why, fired, routine = once(name, folder, 1, before)
        fires += [(name,) + x for x in fired]
        if result == "FAIL" and not old and TESTS[name][0] != Q:
            again, more, _, fired2, routine2 = once(name, folder, 2, before)
            fires += [(name + ", second try",) + x for x in fired2]
            fired, minutes = fired + fired2, minutes + more
            for k, n in routine2.items():
                routine[k] = routine.get(k, 0) + n
            result = "UNSTEADY" if again == "PASS" else "FAIL"
        if old and result == "FAIL" and "harness ended" in why:
            result = "NOT RUN"                          # the games never got going: that proves nothing about the build
        for k, n in routine.items():
            handed[k] = handed.get(k, 0) + n
        if fired and not old:
            silent = sum(x[0].startswith("did not fire") for x in fired)
            why = "%s; desync checks, see below: %d kind(s) fired, %d kind(s) this test plants stayed silent%s" % (
                result, len(fired) - silent, silent, "" if result == "PASS" else ". " + why)
            result = "DESYNC"
        rows.append((name, result, minutes, why))
        print("%-22s %-9s %5.1f min  %s" % (name, result, minutes, "" if result == "PASS" else why[:150]), flush=True)
        table()
    print(os.path.join(folder, "table.md"))
    return [r[1] for r in rows]


def with_build(dll, names, before):
    """The same tests with another build; the test installs get their own back whatever happens."""
    kept = [(os.path.join(d, "dbghelp.dll"), os.path.join(d, "dbghelp.dll.kept")) for d in test_installs()]
    if before:
        subprocess.call(before, shell=True)
    qt.kill()
    for now, keep in kept:
        shutil.copy2(now, keep)
    try:
        for now, _ in kept:
            shutil.copyfile(dll, now)
        results = run(names, before, True)
    finally:
        qt.kill()
        for now, keep in kept:
            os.replace(keep, now)
    good = all(r == "FAIL" for r in results)
    print("they fail on that build, as they should" if good else "NOT PROVEN: a test passed, was skipped or never got going on that build")
    return 0 if good else 1


def main(argv):
    before = argv.pop(argv.index("--before") + 1) if "--before" in argv else None
    old = argv.pop(argv.index("--old") + 1) if "--old" in argv else None
    asked = [a for a in argv[1:] if not a.startswith("--")]
    names = []
    for a in asked:
        if a in SETS:
            names += [n for n, t in TESTS.items() if SETS.index(t[0]) <= SETS.index(a)]
        elif a in TESTS:
            names.append(a)
        else:
            raise SystemExit("there is no test or set called %s (--list)" % a)
    names = list(dict.fromkeys(names))
    if "--list" in argv or not names:
        for n in names or TESTS:
            print("%-22s %-8s %3d min  %s" % (n, TESTS[n][0], TESTS[n][1], " ".join(TESTS[n][2])))
        for s in SETS:
            inside = [t for t in TESTS.values() if SETS.index(t[0]) <= SETS.index(s)]
            print("%s: %d tests, about %d min" % (s, len(inside), sum(t[1] for t in inside)))
        return 0
    if old:
        return with_build(old, names, before)
    return 0 if all(r in ("PASS", "SKIPPED") for r in run(names, before, False)) else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
