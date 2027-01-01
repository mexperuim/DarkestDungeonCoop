"""Guests use curios and disarm traps with their own heroes (host + two guests on Heroes).

    python tools\\prop_test.py go        only walk to the altar and stop there (to look)
    python tools\\prop_test.py hand      a guest uses the altar by hand
    python tools\\prop_test.py item      ... with holy water
    python tools\\prop_test.py both      two guests at the same moment
    python tools\\prop_test.py disarm      a guest disarms a trap
    python tools\\prop_test.py gone      a guest acts while the host walks on
"""
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import camp_test as t  # noqa: E402  (the same three games, clicks and checks)

ROLES, do, log, wait, expect = t.ROLES, t.do, t.log, t.wait, t.expect


def start(setup="altar", corridor="coNO", what="altar_of_light", flags="", host=""):
    r = t.subprocess.run([t.PY, os.path.join(t.HERE, "coop.py"), "session", "--three", "--teams", "HHH", "--no-shot",
                          ] + (["--setup", setup] if setup else []) + ["--host-flags", "hero_ai=2,test_item_outside=none" + (host or ",test_keep_curio=0,test_effect="), "--guest-flags", "hero_ai=2" + (flags or ",test_lag_ms=0,test_bad_asks=0")],
                         capture_output=True, text=True)
    if "session ready" not in r.stdout:
        raise SystemExit("no session:\n" + r.stdout[-400:])
    t.coop.ini_set(t.coop.install_for("host"), "diag", test_item_outside="")
    do("host", "keydown d", "sleep 2500", "keyup d", "sleep 600", "travel " + corridor, "sleep 1200")
    for _ in range(40):
        near = re.findall(r"prop: (within reach: \"\w+\"|nothing)", log("host"))
        if near and what in near[-1]:
            break
        do("host", "keydown d", "sleep 180", "keyup d", "sleep 350")
    expect(wait("guest", r'within reach: "%s"' % what, 5) and wait("guest2", r'within reach: "%s"' % what, 5),
           "every game has the %s within reach" % what)


HAND, LEAVE, WATER = "824 310", "975 310", "733 545"
PAINEL, ESPEC, THING = "371 330", "250 330", "700 290"
CRATE = ("675 410", "730 410", "785 410")       # the party stops a little nearer or farther
GOT = r'effect sync: host.s hero guid=(\d+) got "([^"]+)"'


pack = t.pack


def same_after(what):
    for g in ("guest", "guest2"):
        expect(wait(g, "is used up here too", 8), "%s: it looks used" % g)
    expect(wait("host", "the host has Reynauld selected again", 8), "the host still has its own hero selected")
    time.sleep(2)
    for r in ROLES:
        do(r, "save", "sleep 1200")
    h = {r: t.heroes(r) for r in ROLES}
    expect(h["host"] == h["guest"] == h["guest2"], "health, stress and buffs the same on every game " + what)
    if h["host"] != h["guest"] or h["host"] != h["guest2"]:
        print("       ", h)


def pack_item():
    """No curio: holy water on the guest's own hero, by a right click in the pack."""
    start()
    do("host", "keydown a", "sleep 900", "keyup a", "sleep 600")
    do("guest", "grclick " + WATER, "sleep 1500")
    expect(wait("host", r"asked to use holy_water on their hero guid=7 -- used", 6), "Player 2 uses holy water on its own Painel")
    time.sleep(2)
    for r in ROLES:
        do(r, "save", "sleep 1200")
    h, p = {r: t.heroes(r) for r in ROLES}, {r: pack(r) for r in ROLES}
    expect(h["host"] == h["guest"] == h["guest2"] and h["host"]["Painel"][2] > 0, "Painel has it on every game: %s" % h["host"]["Painel"][2])
    expect(p["host"] == p["guest"] == p["guest2"] and len(p["host"]) > 1 and not p["host"].get("holy_water"), "one spent on every game")


def hand():
    start()
    t.click("guest", PAINEL, THING, HAND)
    expect(wait("host", r"prop: Player 2: Painel uses", 6), "Player 2's Painel uses the altar by hand")
    expect(wait("host", GOT, 10), "it had an effect")
    print("       ", re.findall(GOT, log("host")))
    same_after("after the altar")


def item():
    start()
    t.click("guest2", ESPEC, THING)
    do("guest2", "grclick " + WATER, "sleep 700")
    expect(wait("host", r"prop: Player 3: Espec uses .* with an item", 6), "Player 3's Espec uses holy water on the altar")
    expect(wait("host", r"went on the curio", 5), "the water went on the curio, not on the hero")
    expect(wait("host", GOT, 10), "it had an effect")
    print("       ", re.findall(GOT, log("host")))
    same_after("after the holy water")
    p = {r: pack(r) for r in ROLES}
    expect(p["host"] == p["guest"] == p["guest2"] and len(p["host"]) > 1 and not p["host"].get("holy_water"), "one holy water spent, on every game: %s" % p["host"])


def both():
    start()
    t.together(("guest", PAINEL, THING, HAND), ("guest2", ESPEC, THING, HAND))
    time.sleep(8)
    done = len(re.findall(r"prop: Player \d: \w+ uses", log("host")))
    no = [g for g in ("guest", "guest2") if "the host did not do it" in log(g)]
    expect(done == 1, "two guests at the same moment: used once")
    expect(len(no) == 1, "the other one is told: " + str(re.findall(r"did not do it -- (.*)", log("guest") + log("guest2"))))
    same_after("after two at once")


def gone():
    start(flags=",test_lag_ms=2500")
    t.click("guest2", ESPEC, THING)
    t.click("guest", PAINEL, THING, HAND)
    do("host", "keydown d", "sleep 2200", "keyup d")
    expect(wait("guest", r"the host did not do it -- We've already moved on", 15), "the request arrived too late, and the guest is told")
    expect(wait("guest2", r"the curio's window here is closed", 10), "a window left open closes when the party walks on")
    expect("uses" not in " ".join(re.findall(r"prop: Player.*", log("host"))), "nothing was used")


def disarm():
    start("trap", what=TRAP)
    t.click("guest", "870 422")
    expect(wait("host", r"prop: Player 2: Painel disarms", 6), "Player 2's Painel disarms the trap")
    time.sleep(5)
    same_after("after the trap")


def loot(what="secret_stash", setup="stash", clicks=None):
    """A curio with loot, and nobody touches the host: its loot window comes up, the host takes
    it (test_take_loot), and every game ends with the same pack."""
    start(setup, what=what, host=",test_take_loot=1")
    do("host", "save", "sleep 1200")
    before = pack("host")
    t.click("guest", *(clicks or (PAINEL, THING, HAND)))
    expect(wait("host", r"prop: Player 2: Painel uses", 6), "Player 2's Painel searches the %s" % what)
    expect(wait("host", "the host has Reynauld selected again", 25), "the host has its own hero back once the loot is taken")
    for g in ("guest", "guest2"):
        expect(wait(g, "is used up here too", 8), "%s: it looks used" % g)
    time.sleep(3)
    for r in ROLES:
        do(r, "save", "sleep 1200")
    p, h = {r: pack(r) for r in ROLES}, {r: t.heroes(r) for r in ROLES}
    print("        before %s\n        after  %s" % (before, p["host"]))
    expect(p["host"] == p["guest"] == p["guest2"], "the same pack on every game" + ("" if p["host"] == p["guest"] == p["guest2"] else ": %s" % p))
    expect(h["host"] == h["guest"] == h["guest2"], "health, stress and buffs the same on every game")


def crate():
    """No window: the click on it is the choice."""
    loot("crate", "crate", (PAINEL,) + CRATE)


def hostopen():
    """The host has the altar's window open. A guest's holy water for its own hero must not go
    on that altar, and a guest's own request waits its turn."""
    start(host=",test_keep_curio=1")
    t.click("host", THING)
    do("guest", "grclick " + WATER, "sleep 900")
    expect("asked the host to use holy_water" in log("guest"), "Player 2 asks to use holy water on its hero")
    time.sleep(2)
    expect("asked to use holy_water" not in log("host") and "went on the curio" not in log("host"),
           "it waits while the host's window is open")
    t.click("guest2", ESPEC, THING, HAND)
    time.sleep(1)
    expect("Player 3: Espec uses" not in log("host"), "so does Player 3's request for the altar")
    t.click("host", LEAVE)
    expect(wait("host", r"asked to use holy_water on their hero guid=7 -- used", 8), "window closed: the water goes on Player 2's Painel")
    expect(wait("host", r"prop: Player 3: Espec uses", 10), "then Player 3 gets the altar")
    same_after("after both")
    h = t.heroes("host")
    expect(h["Painel"][2] > 0 and h["Espec"][2] > 0 and h["Reynauld"][2] == 0, "each hero has its own bonus")


def mixed():
    """Two guests at once on the altar: one by hand, one with holy water."""
    start()
    ts = [t.threading.Thread(target=t.click, args=("guest", PAINEL, THING, HAND)),
          t.threading.Thread(target=lambda: (t.click("guest2", ESPEC, THING), do("guest2", "grclick " + WATER, "sleep 700")))]
    [x.start() for x in ts]
    [x.join() for x in ts]
    time.sleep(7)
    done = re.findall(r"prop: Player \d: (\w+) uses \S+( with an item)?", log("host"))
    expect(len(done) == 1, "used once, by %s" % done)
    same_after("after two at once")
    p = {r: pack(r) for r in ROLES}
    left = p["host"].get("holy_water", 0)
    expect(p["host"] == p["guest"] == p["guest2"], "the same pack on every game")
    expect(left == (0 if done and done[0][1] else 1), "the holy water is %s" % ("spent" if not left else "still in the pack"))


def badasks():
    """Requests no honest game sends: all refused, the host stays well."""
    start(flags=",test_lag_ms=0,test_bad_asks=1")
    expect(wait("guest", "TEST -- sent 8 bad requests", 30) or wait("guest2", "TEST -- sent 8 bad requests", 5), "bad requests sent")
    time.sleep(3)
    expect(len(re.findall(r"request was not done", log("host"))) >= 14, "all refused: %d of 16" % len(re.findall(r"request was not done", log("host"))))
    expect("prop: Player" not in "".join(re.findall(r"prop: Player \d: .*", log("host"))), "nothing was used")
    t.click("guest", PAINEL, THING, HAND)
    expect(wait("host", r"prop: Player 2: Painel uses", 8), "an honest request afterwards still works")


def trapboth():
    """The host and a guest click the same trap at the same moment."""
    start("trap", what=TRAP)
    x = [t.threading.Thread(target=t.click, args=(who, "870 422")) for who in ("host", "guest")]
    [k.start() for k in x]
    [k.join() for k in x]
    time.sleep(6)
    n = len(re.findall(r"effect sync: host's hero guid=\d+ got \"(?:Heal Stress TrapD|Lurker)", log("host")))
    expect(n == 1, "the trap acts once (%d)" % n)
    print("        the guest: " + (re.findall(r"prop: the host did.*", log("guest")) or ["had no need to ask"])[-1])
    same()


def same(what="on every game"):
    for r in ROLES:
        do(r, "save", "sleep 1200")
    h, p = {r: t.heroes(r) for r in ROLES}, {r: pack(r) for r in ROLES}
    expect(all(h[r] == h["host"] for r in ROLES) and len(h["host"]) == 4, "health, stress and buffs the same " + what)
    expect(all(p[r] == p["host"] for r in ROLES), "the pack the same " + what + ": %s" % p["host"])
    if not all(h[r] == h["host"] for r in ROLES):
        print("       ", h)
    return h["host"], p["host"]


def lootopen():
    """The host's loot window is open. A guest's item waits; nothing is lost."""
    start("crate", what="crate", host=",test_take_loot=0,test_keep_curio=1")
    t.click("guest", PAINEL, *CRATE)
    expect(wait("host", r"prop: Player 2: Painel uses", 6), "Player 2's Painel opens the crate")
    time.sleep(4)
    t.subprocess.call([t.PY, os.path.join(t.HERE, "coop.py"), "shot", "host"], stdout=t.subprocess.DEVNULL)
    do("guest2", "grclick " + WATER, "sleep 1500")
    print("        Player 3 asked: %s" % ("asked the host to use holy_water" in log("guest2")))
    expect("asked to use holy_water" not in log("host"), "the item waits while the loot is open")
    do("host", "key space", "sleep 1500")
    expect(wait("host", r"asked to use holy_water on their hero guid=8 -- used", 8), "loot taken: Player 3's item is used")
    time.sleep(2)
    same()


def trinket():
    """The host takes a trinket off Reynauld in the dungeon and puts it back on."""
    start()
    before = pack("host")
    do("host", "keydown a", "sleep 900", "keyup a", "sleep 700", "click 1103 672", "sleep 900", "drag 510 652 950 545", "sleep 2500")
    _, p = same("with the trinket off")
    expect(sum(p.values()) == sum(before.values()) + 1, "the trinket is in the pack")
    do("host", "drag 950 545 510 652", "sleep 2500")
    _, p = same("with the trinket on again")
    expect(sum(p.values()) == sum(before.values()), "and out of it")


def shovel():
    """The Shipwreck in the first corridor to the west (coOP) costs one shovel, once, and every
    party comes to stand at the same place behind it."""
    x = t.subprocess.run([t.PY, os.path.join(t.HERE, "coop.py"), "session", "--three", "--teams", "HHH", "--no-shot",
                          "--host-flags", "hero_ai=2,test_walk_speed=600", "--guest-flags", "hero_ai=2,test_walk_speed=600,test_lag_ms=0"],
                         capture_output=True, text=True)
    if "session ready" not in x.stdout:
        raise SystemExit("no session")
    do("host", "keydown d", "sleep 3000", "keyup d", "sleep 1000", "travel coOP", "sleep 1500",
       "keydown d", "sleep 4000", "keyup d", "obstacle", "sleep 3500")
    expect("obstacle -- pressed" in log("host"), "the host digs through the Shipwreck")
    do("host", "keydown d", "sleep 900", "keyup d", "sleep 1500")
    _, p = same("behind the wreck")
    expect(p.get("shovel") == 1, "one shovel used: %s left" % p.get("shovel"))


def mind(role):
    """Every hero's affliction or virtue, from this game's own save."""
    tree, out = t.dsave.load(os.path.join(t.save_dir(role), "persist.roster.json")), {}
    for rd in t.dsave.find(tree, "raw_data"):
        h = t.dsave.nested(rd)
        name = t.dsave.value(t.dsave.find(h, "name")[0]) if t.dsave.find(h, "name") else ""
        if name in t.HERO:
            out[name] = tuple(str(t.dsave.value(f[0])).replace("0100000000", "-") for f in
                              (t.dsave.find(h, "affliction_type_id"), t.dsave.find(h, "virtue_type_id")) if f)
    return out


def afflict():
    """Stress outside a fight takes a hero over 100: the host rolls what he becomes."""
    start("stress95", what="discarded_pack", host=",test_keep_curio=0,test_effect=Stress 2")
    expect(wait("host", r'TEST -- gave hero guid=1 "Stress 2"', 5), "Reynauld (99 stress) gets stress on the first step")
    for wait_s in (0, 12, 15):
        time.sleep(wait_s)
        for r in ROLES:
            do(r, "save", "sleep 1200")
        print("        " + " | ".join("%s %s" % (r, mind(r).get("Reynauld")) for r in ROLES), flush=True)
    m = {r: mind(r) for r in ROLES}
    expect(any(v != "-" for v in m["host"].get("Reynauld", ())), "he became %s on the host" % (m["host"].get("Reynauld"),))
    expect(all(m[r] == m["host"] for r in ROLES), "the same affliction or virtue on every game")
    for g in ("guest", "guest2"):
        expect("broke down on the host, outside a fight -- the same" in log(g) and "could not follow" not in log(g),
               "%s showed it itself, without loading the host's save" % g)
    same("after the break")


TRAP = "lurker"
if __name__ == "__main__":
    which = sys.argv[1] if len(sys.argv) > 1 else "hand"
    if which == "go":
        start(*{"trap": ("trap", "coNO", TRAP), "stash": ("stash", "coNO", "secret_stash"), "crate": ("crate", "coNO", "crate")}.get(sys.argv[-1], ()))
        sys.exit(0)
    try:
        {"shovel": shovel, "trapboth": trapboth, "lootopen": lootopen, "trinket": trinket, "afflict": afflict, "hostopen": hostopen, "mixed": mixed, "badasks": badasks, "loot": loot, "crate": crate, "pack": pack_item, "hand": hand, "item": item, "both": both, "gone": gone, "disarm": disarm}[which]()
        for role in ROLES:
            for pat in ("ACCESS_VIOLATION", "DESYNC @", "raised an exception", "STALL:"):
                if pat in log(role):
                    expect(False, "%s: %s" % (role, pat))
    finally:
        d = os.path.join(os.path.dirname(t.HERE), "research", "prop_test", which)
        os.makedirs(d, exist_ok=True)
        for role in ROLES:
            open(os.path.join(d, role + ".log"), "w", encoding="utf-8").write(log(role))
        t.coop.kill_all()
        for i in ("guest", "guest2"):
            t.coop.ini_set(t.coop.install_for(i), "diag", test_lag_ms=0)
    print("%s %s" % (which, "PASS" if not t.bad else "FAIL: " + "; ".join(t.bad)))
    sys.exit(1 if t.bad else 0)
