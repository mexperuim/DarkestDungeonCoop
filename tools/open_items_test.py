"""The checklist items that had no test of their own.

    python tools\\open_items_test.py costly      a guest's camping skill costs more respite than is left
    python tools\\open_items_test.py window      a guest's game dies with the altar's window open; the altar stays free
    python tools\\open_items_test.py lootwalk    the party cannot walk on while the host's loot window is open
    python tools\\open_items_test.py held        the host cannot walk on while a guest is loading back in
    python tools\\open_items_test.py heldkey     ... nor when it was already walking
    python tools\\open_items_test.py heldmouse   ... with the mouse
    python tools\\open_items_test.py hunger      a hunger check: the party eats from the shared pack
    python tools\\open_items_test.py obstacle    everybody reaches an obstacle, one on a slow line, and walks on
    python tools\\open_items_test.py event       the first fight under a town event
"""
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import camp_test as t  # noqa: E402
import coop  # noqa: E402
import cove_full  # noqa: E402
import cove_map  # noqa: E402
import prop_test as p  # noqa: E402

expect, wait, log, do = t.expect, t.wait, t.log, t.do


def where(role="host"):
    """The x the lead hero stands at in this game."""
    n = len(re.findall(r"lead hero stands at x", log(role)))
    do(role, "where", "sleep 100")
    wait(role, r"lead hero stands at x", 5, n + 1)
    return int(re.findall(r"lead hero stands at x (-?\d+)", log(role))[-1])


def walk(gated=False):
    """The host holds the walk key for a while; how far the party got."""
    key, x = "gkeydown" if gated else "keydown", where()
    do("host", key + " d", "sleep 1500", key.replace("down", "up") + " d", "sleep 600")
    return where() - x


def open_window(role, hero):
    """The altar's window, opened by a click on it: the party stops a little nearer or farther."""
    for spot in (p.THING, "660 290", "620 290", "580 290"):
        if "opens here" not in log(role):
            t.click(role, hero, spot)
    expect("opens here" in log(role), "%s: the altar's window is open" % role)


def costly():
    """The game's own button already refuses what the respite on this screen does not pay for. Here
    the guest's screen still shows enough, and the host's game has 1 left."""
    t.start()
    do("host", "respite 1", "sleep 300")
    t.click("guest", t.HERO["Painel"], t.SKILL[1], t.HERO["Reynauld"])
    expect(wait("guest", "asked the host to use a camping skill", 5), "Player 2 asks for a skill")
    expect(wait("host", r"Player 2's camping skill was not used -- There isn't enough respite", 8), "the host refuses it")
    expect(wait("guest", r"say: \"There isn't enough respite", 8), "the hero says why")
    expect("uses a camping skill" not in log("host"), "nothing was used")
    t.rest()
    for r in t.ROLES:
        expect(wait(r, r"campfire screen CLOSED", 60), "%s: the camp ended" % r)
    time.sleep(4)
    for r in t.ROLES:
        do(r, "save", "sleep 1200")
    h = {r: t.heroes(r) for r in t.ROLES}
    expect(h["host"] == h["guest"] == h["guest2"] and len(h["host"]) == 4, "health, stress and buffs the same on every game")


def window():
    p.start()
    open_window("guest", p.PAINEL)
    expect("prop: Player 2" not in log("host"), "Player 2 has only opened its window")
    coop.kill_all("guest")
    expect(wait("host", "Player 2 lost", 20), "the host sees it gone")
    open_window("guest2", p.ESPEC)
    t.click("guest2", p.HAND)
    expect(wait("host", r"prop: Player 3: Espec uses", 10), "Player 3 can use the altar")
    expect(wait("host", p.GOT, 10), "it had an effect")


def lootwalk():
    p.start("crate", what="crate", host=",test_take_loot=0,test_keep_curio=1")
    t.click("guest", p.PAINEL, *p.CRATE)
    expect(wait("host", r"prop: Player 2: Painel uses", 6), "Player 2's Painel opens the crate")
    time.sleep(4)
    far = walk()
    expect(abs(far) < 5, "loot open: the party stays where it is (%d)" % far)
    do("host", "key space", "sleep 1500")
    far = walk()
    expect(far > 100, "loot taken: it walks on (%d)" % far)


def comes_back():
    """Player 2's game ends and starts again. Returns how many holds the host had before."""
    lost = len(re.findall("Player 2 lost", log("host")))
    coop.kill_all("guest")
    expect(wait("host", "Player 2 lost", 20, lost + 1), "the host sees it gone")
    holds = len(re.findall("sync barrier: HOLDING", log("host")))
    coop.launch("guest", coop.GUEST_SLOT, flags_override={"hero_ai": 2, "test_lag_ms": 0})
    return holds


def back_in():
    expect("IN THE RAID" not in log("guest"), "(it was still loading then)")
    expect(wait("guest", r"IN THE RAID", 120), "the guest is back in the dungeon")
    released = log("host").count("sync barrier: HOLDING")
    expect(wait("host", r"sync barrier: released", 30, released), "the host's wait is over")
    time.sleep(3)


def held():
    p.start()
    holds = comes_back()
    expect(wait("host", "sync barrier: HOLDING", 90, holds + 1), "the host waits for it")
    far = walk(gated=True)
    expect(abs(far) < 5, "the host's party stays where it is (%d)" % far)
    back_in()
    far = walk(gated=True)
    expect(far > 100, "then the host walks on (%d)" % far)


def heldmouse():
    """The same with the left button held on the scene, the other way to walk."""
    heldkey("gdown 1150 300", "gup 1150 300")


def heldkey(press="gkeydown d", release="gkeyup d"):
    """The host is already walking, key down, when the player connects."""
    p.start(host=",test_keep_curio=0,test_effect=,test_walk_speed=120")
    holds = comes_back()
    x = where()
    do("host", press, "sleep 100")
    expect(wait("host", "sync barrier: HOLDING", 90, holds + 1), "the host waits for it")
    stopped = where()
    expect(stopped - x > 50, "the host was walking (%d)" % (stopped - x))
    time.sleep(1.5)
    a = where()
    time.sleep(1.5)
    expect(abs(where() - a) < 5 and a - stopped < 100, "the party stops for the wait (%d, %d)" % (a - stopped, where() - a))
    do("host", release, "sleep 100")
    back_in()
    expect(abs(where("guest") - where()) < 15, "both stand in the same place (%d, %d)" % (where("guest"), where()))
    far = walk(gated=True)
    expect(far > 50, "then the host walks on (%d)" % far)


def session(*extra, host="", guests=",test_lag_ms=0"):
    r = t.subprocess.run([t.PY, os.path.join(t.HERE, "coop.py"), "session", "--three", "--teams", "HHH", "--no-shot",
                          "--host-flags", "hero_ai=2,test_walk_speed=600" + host,
                          "--guest-flags", "hero_ai=2,test_walk_speed=600" + guests] + list(extra), capture_output=True, text=True)
    if "session ready" not in r.stdout:
        raise SystemExit("no session:\n" + r.stdout[-400:])


def hunger():
    """A hunger check on the first tile: the host is asked, eats, and every game has the same after it."""
    session("--setup", "hunger")
    do("host", "save", "sleep 1200")
    before = p.pack("host")
    do("host", "keydown d", "sleep 2500", "keyup d", "sleep 600", "travel coNO", "sleep 1200", "keydown d", "sleep 1200", "keyup d", "sleep 2500")
    if "hunger prompt answered" not in log("host"):
        do("host", "click 820 377", "sleep 2500")
    time.sleep(3)
    _, after = p.same("after the hunger check")
    food = {k: (before.get(k, 0), after.get(k, 0)) for k in before if before.get(k) != after.get(k)}
    print("        changed in the pack: %s" % food)
    expect(len(food) == 1 and list(food.values())[0][0] - list(food.values())[0][1] == 4, "the party of four ate four")


def obstacle():
    """Everybody comes to stand at the Shipwreck together, one of them on a slow line; the host
    digs, and everybody walks on."""
    session("--guest2-flags", "test_lag_ms=1500")
    do("host", "keydown d", "sleep 3000", "keyup d", "sleep 1000", "travel coOP", "sleep 1500", "keydown d", "sleep 4000", "keyup d", "sleep 4000")
    at = {r: where(r) for r in t.ROLES}
    expect(max(at.values()) - min(at.values()) < 15, "all stand at the wreck: %s" % at)
    do("host", "obstacle", "sleep 3500")
    expect("obstacle -- pressed" in log("host"), "the host digs through it")
    far = walk()
    expect(far > 100, "the host walks on (%d)" % far)
    time.sleep(4)
    at = {r: where(r) for r in t.ROLES}
    expect(max(at.values()) - min(at.values()) < 15, "everybody came along: %s" % at)
    p.same("behind the wreck")


def way_to_a_fight(areas, start):
    """[(corridor, room), ...] to the nearest fight, round obstacles and unknown traps where possible."""
    seen, queue = set(), [(0, start, [])]
    while queue:
        cost, room, path = queue.pop(queue.index(min(queue)))
        if room in seen:
            continue
        seen.add(room)
        legs = [path[-1][0], room] if path else []
        if any(tile["mash_index"] != -1 for a in legs for tile in areas[a]["tiles"]):
            return path
        for _, corridor in areas[room]["doors"]:
            for far in areas:
                if far != room and far != corridor and corridor in [d for _, d in areas[far]["doors"]]:
                    queue.append((cost + 1 + 10 * sum(tile["content"] == 4 for tile in areas[corridor]["tiles"]), far, path + [(corridor, far)]))
    raise SystemExit("no fight on this map")


def event():
    """The Cove's town event ("Gentle Tide": +15% damage there) and the first fight under it, on the
    map the game makes for the quest."""
    session("--setup", "cove_event", host=",test_take_loot=1")
    since = time.strftime("%H:%M:%S")
    do("host", "sleep 8000", "click 1008 106", "sleep 2500", "click 640 673", "sleep 4000", "click 845 326", "sleep 1500",
       "click 640 673", "sleep 4000", "click 640 673", "sleep 3000", "click 632 390", "sleep 1000")
    for r in t.ROLES:
        end = time.time() + 120
        while time.time() < end and coop.current_state(r) != 8:
            if coop.current_state(r) == 25:
                do(r, "key space", "sleep 1200")
            time.sleep(1)
        expect(coop.current_state(r) == 8, "%s: in the dungeon" % r)
    expect(wait("host", "sync barrier: released", 60), "the host's wait is over")
    for r in t.ROLES:
        do(r, "sleep 2000", "save", "sleep 1200")
        raw = open(os.path.join(t.save_dir(r), "persist.roster.json"), "rb").read()
        expect(raw.count(b"town_event_cove_damage_low") >= 4, "%s: the event's bonus is on the four heroes" % r)
    areas, start = cove_map.load_map(t.save_dir("host"))
    way = way_to_a_fight(areas, start)
    print("        the way to a fight: %s" % way, flush=True)
    cove_full.BLOCKED = {c for c, a in areas.items() if any(tile["content"] == 4 for tile in a["tiles"])}
    for corridor, room in way:
        wrong = cove_full.leg(corridor, room, since)
        if wrong or "battle over" in log("host"):
            break
    expect("battle over" in log("host"), "a fight was played (%s)" % wrong)
    t.fights_same("the fight under the town event")
    p.same("after the fight")


if __name__ == "__main__":
    try:
        for case in sys.argv[1:] or ["costly", "window", "lootwalk", "held", "heldkey", "heldmouse", "hunger", "obstacle", "event"]:
            print(case, flush=True)
            {"costly": costly, "window": window, "lootwalk": lootwalk, "held": held, "heldkey": heldkey, "heldmouse": heldmouse,
             "hunger": hunger, "obstacle": obstacle, "event": event}[case]()
            for role in t.ROLES:
                bad = [x for x in ("ACCESS_VIOLATION", "DESYNC @", "raised an exception", "STALL:") if x in log(role)]
                expect(not bad, "%s: nothing went wrong %s" % (role, bad or ""))
            d = os.path.join(os.path.dirname(t.HERE), "research", "open_items", case)
            os.makedirs(d, exist_ok=True)
            for role in t.ROLES:
                open(os.path.join(d, role + ".log"), "w", encoding="utf-8").write(log(role))
            coop.kill_all()
    finally:
        coop.kill_all()
    print("FAIL: " + "; ".join(t.bad) if t.bad else "PASS")
    sys.exit(bool(t.bad))
