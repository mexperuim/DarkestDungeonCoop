"""Regression battery: the scenarios past fixes were verified with, one after another.

    python tools\\regress.py                 every scenario
    python tools\\regress.py lag hound       only these (by name)
    python tools\\regress.py --list

Each scenario starts a fresh session (coop.py, dev build), plays to its goal, then:
check_fight + check_run of the host log against every guest log, and counts of
STALL / DESYNC / FIX DESYNC / crash dumps. Logs go to research\\regress_<date>\\<name>.
The games are killed between scenarios. Summary: research\\regress_<date>\\summary.txt.
"""
import glob
import os
import re
import shutil
import subprocess
import sys
import time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rig  # noqa: E402  (where the game installs are)
import shot  # noqa: E402  (which install sits in which seat)

HERE = os.path.dirname(os.path.abspath(__file__))
DEV = os.path.dirname(HERE)
PY = sys.executable
COMMON = rig.COMMON
HOST_LOG = COMMON + r"\DarkestDungeon2\_windows\win64\ddcoop-host.log"
# guest n's install, from the installs' own ddcoop.ini (harness_seat): guest, guest2..guest7
_SEATS = shot.installs_by_role()
GUEST_DIRS = [os.path.basename(_SEATS[r]) for r in
              ["guest"] + ["guest%d" % n for n in range(2, 8)] if r in _SEATS]
OUT = os.path.join(DEV, "research", "regress_" + time.strftime("%Y-%m-%d"))

WALK = [PY, os.path.join(HERE, "cove_walk.py")]
FULL = [PY, os.path.join(HERE, "cove_full.py")]
COOP = [PY, os.path.join(HERE, "coop.py")]
AI = "hero_ai=2,test_walk_speed=600"
LAG = "test_lag_ms=150,test_jitter_ms=100"

# name, command, guests, fights to wait for after the command returns, note
SCENARIOS = [
    ("coop3", WALK + ["--three", "--teams", "HHM", "--play-through",
                      "--host-flags", AI + ",test_take_loot=1", "--guest-flags", AI], 2, 0,
     "3 players HHM: rooP fight, loot, corridor fight coPQ"),
    ("heroes3", WALK + ["--three", "--teams", "HHH", "--host-flags", AI, "--guest-flags", AI], 2, 1,
     "3 players all on Heroes"),
    ("pvp", WALK + ["--three", "--teams", "HMH", "--host-flags", AI, "--guest-flags", AI], 2, 1,
     "PvP seating: guest1 plays the monsters"),
    ("guestplays", WALK + ["--three", "--teams", "HHM", "--guest-plays", "--host-flags", AI,
                           "--guest-flags", AI], 2, 1, "monster player commands through panel questions"),
    ("lag_retreat", WALK + ["--three", "--teams", "HHM", "--host-flags", AI + ",test_retreat=1," + LAG,
                            "--guest-flags", AI + "," + LAG], 2, 1,
     "150+100 ms lag; the host retreats from the fight"),
    ("fixdesync", WALK + ["--three", "--teams", "HHM", "--host-flags", AI, "--guest-flags", AI,
                          "--first-guest-flags", "test_fix_desync_fight=40"], 2, 1,
     "a guest presses FIX DESYNC mid-fight; everyone reloads and fights on"),
    ("drop_action", WALK + ["--three", "--teams", "HHM", "--host-flags", AI,
                            "--guest-flags", AI + ",test_drop_action=3"], 2, 1,
     "a decision is lost on the wire; the stall is proven and repaired"),
    ("fight_item", WALK + ["--three", "--teams", "HHH", "--host-flags", AI,
                           "--guest-flags", AI + ",fight_item=holy_water,fight_item_panel=1"], 2, 1,
     "guests use an item in the fight through the item grid"),
    ("stress95", WALK + ["--three", "--teams", "HHM", "--setup", "stress95", "--host-flags", AI,
                         "--guest-flags", AI], 2, 1, "every hero at 95 stress: resolve checks"),
    ("hound", WALK + ["--three", "--teams", "HHM", "--setup", "hound", "--host-flags", AI,
                      "--guest-flags", AI + ",test_item_outside=dog_treats,fight_item_hero=Buci"], 2, 1,
     "a guest uses Dog Treats outside the fight (host does it for everyone)"),
    ("tile_mismatch", WALK + ["--three", "--teams", "HHM", "--host-flags", AI,
                              "--guest-flags", AI + ",test_tile_mismatch=1"], 2, 1,
     "a guest's copy of the fight tile differs; the host's wins"),
    ("four", WALK + ["--four", "--teams", "HHHM", "--host-flags", AI, "--guest-flags", AI], 3, 1,
     "4 players"),
    ("eight", WALK + ["--players", "8", "--host-flags", AI, "--guest-flags", AI], 7, 1,
     "8 players (extras on Spectators)"),
    ("steam_self", WALK + ["--three", "--teams", "HHM", "--host-flags", AI + ",steam_self_test=1",
                           "--guest-flags", AI + ",steam_self_test=1,steam_test_join=1"], 2, 1,
     "both guests joined through the Steam bridge (one account)"),
    ("farmstead", COOP + ["session", "--three", "--teams", "HHM", "--seed", "farmstead",
                          "--host-flags", AI + ",test_wave_onward=1", "--guest-flags", AI], 2, 1,
     "Farmstead: Onward, waves from the host's dice"),
    ("necromancer", COOP + ["session", "--three", "--teams", "HHM", "--seed", "necromancer",
                            "--host-flags", AI, "--guest-flags", AI], 2, 1,
     "mid-boss save (Necromancer Apprentice): resume and play it out"),
    ("embark", COOP + ["session", "--three", "--teams", "HHM", "--seed", "hamlet",
                       "--host-flags", AI + ",test_embark_warning=1",
                       "--guest-flags", AI + ",test_embark_warning=1"], 2, 0,
     "Hamlet: embark with a warning dialog; guests follow the host's answer"),
    ("deathsdoor", FULL + ["--teams", "HHM", "--setup", "deathsdoor",
                           "--route", "coNO:rooN,coMN:rooM"], 2, 0,
     "the party at 1 HP (tools/setups.py, every game) walks onto the coNO Lurker trap: Death's Door "
     "outside a fight"),
    ("collector", FULL + ["--teams", "HHM", "--host-extra", "test_force_conditional=1"], 2, 0,
     "conditional encounters forced on the host (The Collector once the bag is full)"),
    ("cove_full", FULL + ["--teams", "HHM"], 2, 0,
     "the whole Cove expedition: every room fight, leave, results, Hamlet"),
]


DEV_INSTALLS = ["DarkestDungeon", "DarkestDungeon2"] + ["DarkestDungeon%d" % i for i in range(3, 9)]
TEST_KEY = re.compile(r"^\s*(test_\w+|steam_\w+|fight_item\w*|draw_callers)\s*=", re.I)


def clean_inis():
    # coop.py writes --host-flags / --guest-flags into the inis and never takes them
    # out, so one scenario's switches (test_retreat, lag, drop_action...) rode into
    # every later one (first battery, 2026-12-07). Every test switch goes; each
    # scenario sets its own.
    for d in DEV_INSTALLS:
        p = os.path.join(COMMON, d, "_windows", "win64", "ddcoop.ini")
        if not os.path.exists(p):
            continue
        with open(p, encoding="utf-8", errors="replace") as f:
            lines = f.readlines()
        keep = [l for l in lines if not TEST_KEY.match(l)]
        if len(keep) != len(lines):
            with open(p, "w", encoding="utf-8") as f:
                f.writelines(keep)


def tstamp():
    return time.strftime("%H:%M:%S")


def kill():
    subprocess.call(COOP + ["kill"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    subprocess.call(["taskkill", "/F", "/IM", "Darkest.exe"], stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL)
    time.sleep(3)


def lines_since(path, since):
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return [l for l in f if l[1:13] >= since]
    except OSError:
        return []


def wait_fights(n, since, limit=900):
    end = time.time() + limit
    while time.time() < end:
        if sum(1 for l in lines_since(HOST_LOG, since) if "battle over" in l) >= n:
            return True
        if not any(True for _ in os.popen('tasklist /FI "IMAGENAME eq Darkest.exe" /NH')
                   if "Darkest" in _):
            return False
        time.sleep(5)
    return False


# Scenarios with no fight to compare: wait (up to 5 min) until EVERY guest log has
# this line since the start; that is the pass check instead of check_fight.
EXPECT = {
    "embark": r"hamlet: the host's Embark gave this game a warning|Embark warning .* was not shown",
}


def wait_guests(pat, guests, since, limit=300):
    end = time.time() + limit
    paths = [os.path.join(COMMON, GUEST_DIRS[i], "_windows", "win64", "ddcoop-guest.log")
             for i in range(guests)]
    while time.time() < end:
        if all(any(re.search(pat, l) for l in lines_since(p, since)) for p in paths):
            time.sleep(10)   # let what follows the answer play out
            return True
        time.sleep(5)
    return False


def run(name, cmd, guests, fights, note, summary):
    d = os.path.join(OUT, name)
    os.makedirs(d, exist_ok=True)
    clean_inis()
    since = tstamp()
    t0 = time.time()
    print("[%s] %s -- %s" % (since, name, note), flush=True)
    with open(os.path.join(d, "harness.txt"), "w") as out:
        rc = subprocess.call(cmd, stdout=out, stderr=subprocess.STDOUT, timeout=3600)
    ok_fights = True
    if rc == 0 and fights:
        ok_fights = wait_fights(fights, since)
    if rc == 0 and name in EXPECT:
        ok_fights = wait_guests(EXPECT[name], guests, since)
    time.sleep(5)
    # logs
    shutil.copy(HOST_LOG, os.path.join(d, "host.log"))
    gl = []
    for i in range(guests):
        p = os.path.join(COMMON, GUEST_DIRS[i], "_windows", "win64", "ddcoop-guest.log")
        if os.path.exists(p):
            q = os.path.join(d, "guest%d.log" % (i + 1))
            shutil.copy(p, q)
            gl.append(q)
    dumps = []
    for g in ["DarkestDungeon2"] + GUEST_DIRS[:guests]:
        for p in glob.glob(os.path.join(COMMON, g, "_windows", "win64", "ddcoop-crash-*.dmp")):
            if os.path.getmtime(p) >= t0:
                dumps.append(p)
                shutil.copy(p, d)
    kill()
    verdicts = []
    bad = 0
    host = os.path.join(d, "host.log")
    for q in gl:
        for tool in ("check_fight.py", "check_run.py"):
            r = subprocess.run([PY, os.path.join(HERE, tool), host, q], capture_output=True,
                               text=True, errors="replace")
            txt = r.stdout + r.stderr
            open(q.replace(".log", "_" + tool.replace(".py", ".txt")), "w").write(txt)
            fails = len(re.findall(r"^FAIL", txt, re.M))
            if tool == "check_fight.py" and name in EXPECT:
                v = "PASS" if ok_fights else "FAIL"   # judged by the expected line above
            elif tool == "check_fight.py" and "retreat" in name:
                # the host retreats on its first turn: nothing to compare -- every guest
                # must have retreated with it instead
                g = open(q, encoding="utf-8", errors="replace").read()
                v = "PASS" if ("this party retreats too" in g and "walk-out is over" in g) else "FAIL"
            elif tool == "check_fight.py" and name in ("drop_action", "fixdesync"):
                # the stall / reload IS the test: pass when the only failures are the
                # proven stalls themselves (each repaired by one reload)
                fl = re.findall(r"^FAIL.*$", txt, re.M)
                v = "PASS" if all("STALL" in f for f in fl) else "FAIL"
            elif tool == "check_fight.py":
                v = "PASS" if re.search(r"^PASS\s+the fight played out the same", txt, re.M) else "FAIL"
            else:
                v = "PASS" if fails == 0 else "FAIL(%d)" % fails
            if not v.startswith("PASS"):
                bad += 1
            verdicts.append("%s %s=%s" % (os.path.basename(q)[:-4], tool[6:-3], v))
    counts = {}
    for p in [host] + gl:
        for l in lines_since(p, since):
            for k, pat in (("STALL", "STALL:"), ("DESYNC", "DESYNC @"), ("RELOAD", "desync fix / guest joined mid-campaign"),
                           ("exception", "raised an exception")):
                if pat in l:
                    counts[k] = counts.get(k, 0) + 1
    expected_fix = name in ("fixdesync", "drop_action")
    if rc != 0:
        bad += 1
    if not ok_fights:
        bad += 1
    if dumps:
        bad += 1
    if counts.get("exception"):
        bad += 1
    if (counts.get("STALL") or counts.get("DESYNC")) and not expected_fix:
        bad += 1
    status = "PASS" if bad == 0 else "FAIL"
    line = "%-14s %s  %3d min  harness=%s fights=%s %s %s%s" % (
        name, status, (time.time() - t0) / 60, "ok" if rc == 0 else "rc%d" % rc,
        "ok" if ok_fights else "NOT DONE", " ".join(verdicts),
        " ".join("%s=%d" % kv for kv in sorted(counts.items())),
        " CRASH DUMP" if dumps else "")
    print(line, flush=True)
    summary.write(line + "\n")
    summary.flush()
    return status


def main(argv):
    if "--list" in argv:
        for s in SCENARIOS:
            print("%-14s %s" % (s[0], s[4]))
        return 0
    want = [a for a in argv[1:] if not a.startswith("--")]
    os.makedirs(OUT, exist_ok=True)
    kill()
    res = []
    with open(os.path.join(OUT, "summary.txt"), "a") as summary:
        summary.write("=== regression %s (dev build) ===\n" % time.strftime("%Y-%m-%d %H:%M"))
        for s in SCENARIOS:
            if want and s[0] not in want:
                continue
            try:
                res.append(run(*s, summary=summary))
            except Exception as e:  # noqa: BLE001
                kill()
                summary.write("%-14s ERROR %s\n" % (s[0], e))
                print("%s ERROR %s" % (s[0], e), flush=True)
                res.append("ERROR")
        summary.write("=== %d of %d PASS ===\n" % (res.count("PASS"), len(res)))
    clean_inis()
    print("done: %d of %d PASS -- %s" % (res.count("PASS"), len(res), OUT), flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
