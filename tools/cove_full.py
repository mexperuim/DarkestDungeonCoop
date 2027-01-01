"""A whole Cove expedition, automatic: seed -> every room fight -> leave -> results -> Hamlet.

    python tools\\cove_full.py [--teams HHM]

The seed's quest is "cleanse / battle_all_rooms": the fights in rooP, rooQ, rooM and rooB
(tools\\cove_map.py prints the map). The route clears them with as little walking as the
map allows; the corridor fights in coPQ, coHN and coBH come along the way.

    rooO -coOP(Shipwreck)- rooP -coPQ- rooQ   back to rooO -coNO- rooN -coMN- rooM
    back to rooN -coHN- rooH -coBH- rooB      then leave, results, the Hamlet

The heroes play themselves (hero_ai=2) on the host and the first guest; the host takes
its loot (test_take_loot=1); everyone walks at speed 600 (test_walk_speed). Those [diag]
keys are left in the test inis by coop.py: clear them afterwards (coop.py kill does not).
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
GAMES = rig.COMMON
HOST_LOG = GAMES + r"\DarkestDungeon2\_windows\win64\ddcoop-host.log"
# The guests' installs from their own ddcoop.ini (harness_seat), as coop.py reads them.
GUEST_LOGS = [os.path.join(coop.install_for(r), "_windows", "win64", "ddcoop-guest.log")
              for r in ("guest", "guest2")]

# (corridor out of the room we stand in, room at its far end)
ROUTE = [("coOP", "rooP"), ("coPQ", "rooQ"), ("coPQ", "rooP"), ("coOP", "rooO"),
         ("coNO", "rooN"), ("coMN", "rooM"), ("coMN", "rooN"), ("coHN", "rooH"),
         ("coBH", "rooB")]
FIGHT_LIMIT_S = 900
BLOCKED = {"coOP"}          # corridors with an obstacle to dig through


def do(*steps):
    coop.send("host", list(steps), timeout=240)


def count(path, pat, since):
    n = 0
    try:
        for line in open(path, encoding="utf-8", errors="replace"):
            if line[1:13] >= since and re.search(pat, line):
                n += 1
    except OSError:
        pass
    return n


def say(text):
    print("[%s] %s" % (time.strftime("%H:%M:%S"), text), flush=True)


def settle_fights(since):
    """Wait while a fight the host started has not ended. False if one never ends."""
    ignited = count(HOST_LOG, r"battle IGNITED", since)
    over = count(HOST_LOG, r"battle over", since)
    if ignited <= over:
        return True
    say("fight %d under way" % ignited)
    deadline = time.time() + FIGHT_LIMIT_S
    while time.time() < deadline:
        time.sleep(5)
        if count(HOST_LOG, r"battle over", since) >= ignited:
            say("fight %d over" % ignited)
            time.sleep(8)    # the loot screen, taken by test_take_loot
            return settle_fights(since)
        for g in GUEST_LOGS + [HOST_LOG]:
            if count(g, r"STALL|DID NOT CLOSE|peer lost|lost \(recv", since):
                say("trouble in %s -- see the log" % os.path.basename(os.path.dirname(
                    os.path.dirname(os.path.dirname(g)))))
                return False
    return False


def leg(corridor, room, since):
    # "host is in" is said once per room; the area-enter dump comes every time.
    here = r'AREA DUMP \(host\) "%s" entered' % room
    before = count(HOST_LOG, here, since)
    # Out of the room: walk to its end (the exit answers only there), then travel.
    for attempt in range(4):
        do("keydown d", "sleep 2500", "keyup d", "sleep 800", "travel %s" % corridor,
           "sleep 1500")
        if not settle_fights(since):
            return "a fight did not end"
        if count(HOST_LOG, r'route: travel done -- "\w+" -> "%s"' % corridor, since) > \
                getattr(leg, "travels", {}).get(corridor, 0):
            break
        say("travel to %s did not go (attempt %d)" % (corridor, attempt + 1))
    else:
        return "could not travel into %s" % corridor
    leg.travels = getattr(leg, "travels", {})
    leg.travels[corridor] = leg.travels.get(corridor, 0) + 1
    say("in %s" % corridor)
    # Through the corridor: walk in chunks, try the far door after each, stop for fights.
    for chunk in range(10):
        key = "d" if chunk < 7 else "a"
        do("keydown %s" % key, "sleep 3000", "keyup %s" % key, "sleep 600")
        if key == "d" and chunk % 2:           # at the very end the door is behind the party
            do("keydown a", "sleep %d" % (300 * chunk), "keyup a", "sleep 600")
        if corridor in BLOCKED and chunk == 0:
            do("obstacle", "sleep 2500")
        if not settle_fights(since):
            return "a fight did not end"
        asked = count(HOST_LOG, r'would not allow "door".*display state 4', since)
        do("door", "sleep 2500")
        if count(HOST_LOG, r'would not allow "door".*display state 4', since) > asked:
            say("a question is open: the party's hunger -- it eats")
            do("click 820 377", "sleep 2500")
        if not settle_fights(since):
            return "a fight did not end"
        if count(HOST_LOG, here, since) > before:
            say("in %s" % room)
            time.sleep(3)
            return None if settle_fights(since) else "a fight did not end"
    return "could not reach %s through %s" % (room, corridor)


def main(argv):
    teams = argv[argv.index("--teams") + 1] if "--teams" in argv else "HHM"
    # --resume N: the games are already running, standing at the start of leg N.
    first = int(argv[argv.index("--resume") + 1]) if "--resume" in argv else 0
    # --host-extra "a=1,b=2": more [diag] flags for the host (e.g. test_force_conditional=1)
    hx = ("," + argv[argv.index("--host-extra") + 1]) if "--host-extra" in argv else ""
    rc = 0 if first else subprocess.call([sys.executable, TOOLS, "session", "--three", "--teams", teams,
                          "--host-flags", "hero_ai=2,test_take_loot=1,test_walk_speed=600" + hx,
                          "--guest-flags", "hero_ai=2,test_walk_speed=600"]
                          + ([a for k in ("--game-args", "--host-args", "--seed", "--setup") if k in argv for a in (k, argv[argv.index(k) + 1])]))
    if rc != 0:
        return "session failed"
    since = time.strftime("%H:%M:%S")
    t0 = time.time()
    # --route "coNO:rooN,coMN:rooM": walk these legs instead (from the start room rooO)
    route = ROUTE
    if "--route" in argv:
        route = [tuple(x.split(":")) for x in argv[argv.index("--route") + 1].split(",")]
    for corridor, room in route[first:]:
        err = leg(corridor, room, since)
        if err:
            return err
    rooms_won = count(HOST_LOG, r"battle over", since)
    say("route done, %d fights won; leaving the dungeon" % rooms_won)
    time.sleep(5)
    do("leave", "sleep 6000")
    for _ in range(24):
        do("next", "sleep 2500")
        if count(HOST_LOG, r"-> 19 \(0x13\)|as_town|IN THE HAMLET", since):
            break
    time.sleep(20)
    say("whole run took %d min" % ((time.time() - t0) / 60))
    for g in [HOST_LOG] + GUEST_LOGS:
        print("== %s: fights over %d, stalls %d, resyncs %d, lost %d" % (
            g.split("\\")[4], count(g, r"battle over", since), count(g, r"STALL", since),
            count(g, r"rejoin requested|resync #", since),
            count(g, r"peer lost|lost \(recv", since)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
