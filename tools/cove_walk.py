"""Cove seed, unattended: fresh session, then walk start room -> corridor -> the rooP
fight, and stop there so something else can play it.

    python tools\\cove_walk.py                 the engine plays the guest's monsters
    python tools\\cove_walk.py --guest-plays   the guest commands them (panel questions)

The route is the one cove_route.py (research\\port_6AA18626) walks; this stops at the
fight instead of waiting it out and taking the loot.
"""
import os
import re
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import coop  # noqa: E402
import rig  # noqa: E402  (where the game installs are)

TOOLS = os.path.join(os.path.dirname(os.path.abspath(__file__)), "coop.py")
HOST_LOG = os.path.join(rig.COMMON, r"DarkestDungeon2\_windows\win64\ddcoop-host.log")


def do(*steps):
    coop.send("host", list(steps), timeout=180)


def seen(path, pat, since):
    try:
        for line in open(path, encoding="utf-8", errors="replace"):
            if re.search(pat, line) and line[1:13] >= since:
                return True
    except OSError:
        pass
    return False


def count(path, pat, since):
    n = 0
    try:
        for line in open(path, encoding="utf-8", errors="replace"):
            if re.search(pat, line) and line[1:13] >= since:
                n += 1
    except OSError:
        pass
    return n


def main(argv):
    extra = ["--guest-plays"] if "--guest-plays" in argv else []
    if "--pvp" in argv:
        extra.append("--pvp")
    if "--three" in argv:
        extra.append("--three")
    if "--four" in argv:
        extra.append("--four")
    if "--players" in argv:
        extra += ["--players", argv[argv.index("--players") + 1]]
    if "--teams" in argv:
        extra += ["--teams", argv[argv.index("--teams") + 1]]
    if "--host-flags" in argv:
        extra += ["--host-flags", argv[argv.index("--host-flags") + 1]]
    if "--guest-flags" in argv:
        extra += ["--guest-flags", argv[argv.index("--guest-flags") + 1]]
    if "--first-guest-flags" in argv:
        extra += ["--first-guest-flags", argv[argv.index("--first-guest-flags") + 1]]
    # --seed <save point>: the same route from a variant of the Cove seed (e.g.
    # "hamlet"); --setup <name> for a generated one (tools/setups.py: stress95, deathsdoor, hound).
    if "--seed" in argv:
        extra += ["--seed", argv[argv.index("--seed") + 1]]
    if "--setup" in argv:   # tools\setups.py, built by coop.py
        extra += ["--setup", argv[argv.index("--setup") + 1]]
    if "--no-shot" in argv:
        extra.append("--no-shot")
    if "--guest2-flags" in argv:
        extra += ["--guest2-flags", argv[argv.index("--guest2-flags") + 1]]
    if subprocess.call([sys.executable, TOOLS, "session"] + extra) != 0:
        return "session failed"
    start = time.strftime("%H:%M:%S")
    # The start room's exit only answers the map once the party stands at the
    # room's end; the first walk sometimes stops short. Confirm, retry.
    for attempt in range(4):
        # "travel" is the engine's own room exit (remote.cpp's route driver), not a
        # map click: no panel tab, hover or pixel to get wrong.
        do("keydown d", "sleep 3000", "keyup d", "sleep 1000", "travel", "sleep 1500")
        if seen(HOST_LOG, r'host is in "coOP"', start):
            print("in the corridor after %d attempt(s)" % (attempt + 1))
            break
        print("travel did not leave the room (attempt %d); walking again" % (attempt + 1))
    else:
        return "could not leave the start room"
    # The Shipwreck: "obstacle" presses its shovel button through the engine's
    # own handler, waiting (up to 15 s) for the dialog to be on screen.
    do("keydown d", "sleep 8000", "keyup d", "obstacle", "sleep 3000",
       "keydown d", "sleep 9000", "keyup d", "sleep 1000", "keydown a", "sleep 1100",
       "keyup a", "sleep 1200", "door", "sleep 3000")
    # The party sometimes stops short of the door (seen 2026-10-04: "door waits --
    # nothing the W key could use is in reach"); walk on and try again.
    for attempt in range(3):
        if seen(HOST_LOG, r'route: door done', start):
            break
        print("door not reached (attempt %d); walking on" % (attempt + 1))
        do("keydown d", "sleep 4000", "keyup d", "sleep 800", "door", "sleep 3000")
    else:
        return "could not reach the rooP door"
    print("at the rooP fight (started %s)" % start)
    if "--play-through" not in argv:
        return 0
    # --play-through: let the fight play out (host test_take_loot=1 takes the
    # loot), then walk on, so what happens AFTER a fight is tested too.
    deadline = time.time() + 900
    while time.time() < deadline and not seen(HOST_LOG, r"battle over", start):
        time.sleep(5)
    if not seen(HOST_LOG, r"battle over", start):
        return "the fight did not end in 15 minutes"
    print("fight over")
    time.sleep(8)
    for attempt in range(3):
        do("keydown d", "sleep 4000", "keyup d", "sleep 1000", "travel", "sleep 3000")
        if seen(HOST_LOG, r"route: travel done", start):
            print("walked on from rooP")
            break
        print("travel did not leave rooP (attempt %d)" % (attempt + 1))
    else:
        return "could not leave rooP after the fight"
    # The corridor beyond holds a fight (coPQ tile 2): the case that stalled a
    # guest at bs_create on 2026-10-22. Walk into it and let it play out.
    do("keydown d", "sleep 12000", "keyup d", "sleep 1000")
    deadline = time.time() + 900
    while time.time() < deadline and count(HOST_LOG, r"battle over", start) < 2:
        time.sleep(5)
    if count(HOST_LOG, r"battle over", start) < 2:
        return "the second fight did not end in 15 minutes"
    print("second fight over")
    return 0



if __name__ == "__main__":
    sys.exit(main(sys.argv))
