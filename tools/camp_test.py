"""A whole camp with a host and two guests who use their own camping skills.

    python tools\\camp_test.py            the camp, then the first fight after it (~5 min)
    python tools\\camp_test.py late       a guest's request reaches the host after it rested
    python tools\\camp_test.py off        the host does not allow it (panel, Teams)

From the save point before_campfire: Reynauld and Dismas are the host's, Painel Player 2's,
Espec Player 3's. Clicks go through the co-op gate as a player's would (gclick).
"""
import os
import re
import subprocess
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import coop  # noqa: E402
import dsave  # noqa: E402

PY, HERE = sys.executable, os.path.dirname(os.path.abspath(__file__))
ROLES = ("host", "guest", "guest2")
SKILL = {1: "371 528", 2: "421 528", 3: "472 528"}
HERO = {"Espec": "405 380", "Painel": "527 380", "Dismas": "750 380", "Reynauld": "865 380"}
REST, bad = "640 194", []


def log(role):
    return open(coop.log_path(coop.install_for(role)), encoding="utf-8", errors="replace").read()


def wait(role, pat, secs, n=1):
    end = time.time() + secs
    while time.time() < end:
        if len(re.findall(pat, log(role))) >= n:
            return True
        time.sleep(0.5)
    return False


def do(role, *steps):
    subprocess.call([PY, os.path.join(HERE, "coop.py"), "do", role] + list(steps), stdout=subprocess.DEVNULL)


def click(role, *spots):
    steps = []
    for s in spots:
        steps += [("click " if role == "host" else "gclick ") + s, "sleep 700"]
    do(role, *steps)


def together(*jobs):
    ts = [threading.Thread(target=click, args=j) for j in jobs]
    [t.start() for t in ts]
    [t.join() for t in ts]


def expect(ok, what):
    print(("  ok    " if ok else "  WRONG ") + what, flush=True)
    if not ok:
        bad.append(what)


def save_dir(role):
    if role == "host":
        return coop.profile_dir(coop.HOST_SLOT)
    n, slot = {"guest": ("1", coop.GUEST_SLOT), "guest2": ("2", coop.GUEST2_SLOT)}[role]
    return os.path.join(coop.COOP_ROOT, "joined", n, "profile_%d" % slot)


def rest():
    """The host rests. The Respite panel with its button is away while a skill plays out, so
    this clicks as a person would: until the button is there. Says how many clicks it took."""
    for n in range(1, 16):
        click("host", REST)
        if wait("guest", r"the host is breaking camp", 1.5):
            print("        rested at click %d" % n)
            return
    expect(False, "the host could rest")


def heroes(role):
    d = save_dir(role)
    t = dsave.load(os.path.join(d, "persist.roster.json"))
    out = {}
    for rd in dsave.find(t, "raw_data"):
        h = dsave.nested(rd)
        name = dsave.value(dsave.find(h, "name")[0]) if dsave.find(h, "name") else ""
        if name in HERO:
            groups = [c for g in dsave.find(h, "buff_group") for c in g.get("children") or []]
            out[name] = (dsave.value(dsave.find(h, "m_Stress")[0]), dsave.value(dsave.find(h, "current_hp")[0]), len(groups))
    return out


def start(guest_flags=""):
    r = subprocess.run([PY, os.path.join(HERE, "coop.py"), "session", "--three", "--teams", "HHH", "--no-shot",
                        "--seed", "before_campfire", "--host-flags", "hero_ai=2,test_walk_speed=600,test_item_outside=firewood",
                        "--guest-flags", "hero_ai=2,test_walk_speed=600" + (guest_flags or ",test_lag_ms=0")], capture_output=True, text=True)
    if "session ready" not in r.stdout:
        raise SystemExit("no session:\n" + r.stdout[-400:])
    for g in ROLES[1:]:
        wait(g, r"took the host's dice for the campfire", 60)
    time.sleep(2)
    click("host", "667 150")
    for g in ROLES[1:]:
        if not wait(g, r"Click me to use my camping skills", 40):
            raise SystemExit("%s never reached the skills" % g)
    time.sleep(2)


def first():
    """Only the start: do both guests' very first clicks count? Logs kept on a failure."""
    start()
    both_at_once()
    ok = all(wait(g, "asked the host", 3) for g in ROLES[1:])
    expect(ok, "the first clicks of both guests")
    if not ok:
        d = os.path.join(os.path.dirname(HERE), "research", "camp_start", time.strftime("lost_%H%M%S"))
        os.makedirs(d, exist_ok=True)
        for r in ROLES:
            open(os.path.join(d, r + ".log"), "w", encoding="utf-8").write(log(r))
            subprocess.call([PY, os.path.join(HERE, "coop.py"), "shot", r], stdout=subprocess.DEVNULL)


def both_at_once():
    together(("guest", HERO["Painel"], SKILL[1], HERO["Reynauld"]), ("guest2", HERO["Espec"], SKILL[1], HERO["Dismas"]))


def camp():
    start()
    both_at_once()
    time.sleep(1)
    expect(len(re.findall(r"camp: Player \d uses a camping skill", log("host"))) == 2, "two guests at the same moment: both skills done")
    click("guest", SKILL[1], HERO["Dismas"])
    click("guest2", HERO["Reynauld"], SKILL[2], HERO["Painel"])
    expect("I'm not your hero" in log("guest2"), "a guest cannot use the host's hero")
    expect(len(re.findall(r"asked the host", log("guest"))) == 1, "a skill already used tonight is not asked for again")
    time.sleep(6)          # the skills just used have played out
    click("host", SKILL[1])
    together(("guest", HERO["Painel"], SKILL[2], HERO["Dismas"]), ("guest2", HERO["Espec"], SKILL[3], HERO["Reynauld"]))
    click("host", HERO["Espec"])
    expect("the host's own click came too late" in log("host"), "the host's second click after the guests spent the respite: refused")
    click("guest", REST)
    expect("phase 7" not in log("guest"), "a guest cannot end the camp")
    rest()
    for r in ROLES:
        expect(wait(r, r"campfire screen CLOSED", 40), "%s: the camp ended" % r)
    time.sleep(5)
    h = {r: heroes(r) for r in ROLES}
    expect(h["host"] == h["guest"] == h["guest2"] and len(h["host"]) == 4, "health, stress and buffs the same on every game")
    if "IGNITED" not in log("host"):
        do("host", "keydown d", "sleep 2500", "keyup d", "sleep 600", "travel coHI", "sleep 1500", "keydown d", "sleep 3500", "keyup d")
    if wait("host", "battle IGNITED", 20) and wait("host", "battle over", 240):
        time.sleep(4)
        d = os.path.join(coop.DEV if hasattr(coop, "DEV") else os.path.dirname(HERE), "research", "camp_test")
        os.makedirs(d, exist_ok=True)
        for r in ROLES:
            open(os.path.join(d, r + ".log"), "w", encoding="utf-8").write(log(r))
        for g in ROLES[1:]:
            r = subprocess.run([PY, os.path.join(HERE, "check_fight.py"), os.path.join(d, "host.log"), os.path.join(d, g + ".log")],
                               capture_output=True, text=True, errors="replace")
            expect(bool(re.search(r"^PASS\s+the fight played out the same", r.stdout, re.M)), "the first fight after the camp: %s the same" % g)
    else:
        expect(False, "a fight after the camp")


def late():
    """Rest appears only when nothing affordable is left: the respite (12) goes down to 2, the
    guest asks for a skill of 2, and while that is on its way (4 s) the host spends the 2."""
    start(",test_lag_ms=4000")
    click("guest2", HERO["Espec"], SKILL[1], HERO["Dismas"])
    time.sleep(5)
    click("guest2", SKILL[3], HERO["Dismas"])
    click("guest", HERO["Painel"], SKILL[2], HERO["Dismas"])
    expect(wait("host", r"camp: Player \d uses a camping skill", 15, 3), "three guest skills over a slow line")
    time.sleep(1)
    time.sleep(6)          # the skills just used have played out
    click("host", SKILL[1])
    click("guest", SKILL[1], HERO["Dismas"])
    expect(wait("guest", "asked the host", 3, 2), "the guest asked once more")
    click("host", HERO["Espec"])
    expect(wait("guest", r"did not use this player's camping skill", 15), "the late request got its no")
    print("        " + (re.findall(r"did not use this player's.*", log("guest")) or ["-"])[-1])
    rest()
    for r in ROLES:
        expect(wait(r, r"campfire screen CLOSED", 60), "%s: the camp ended" % r)
    time.sleep(6)
    h = {r: heroes(r) for r in ROLES}
    expect(h["host"] == h["guest"] == h["guest2"] and len(h["host"]) == 4, "health, stress and buffs the same on every game")


def off():
    coop.ini_set(coop.install_for("host"), "coop", guest_camp=0)
    try:
        start()
        click("guest", HERO["Painel"], SKILL[1], HERO["Reynauld"])
        expect(wait("guest", "The host uses the camping skills in this game", 8), "refused, and the hero says why")
        expect("host used camping skill" not in log("host"), "nothing was used")
    finally:
        coop.ini_set(coop.install_for("host"), "coop", guest_camp=1)


if __name__ == "__main__":
    which = sys.argv[1] if len(sys.argv) > 1 else "camp"
    try:
        {"camp": camp, "late": late, "off": off, "first": first}[which]()
        for role in ROLES:
            for pat in ("ACCESS_VIOLATION", "DESYNC @", "raised an exception", "STALL:"):
                expect(pat not in log(role), "%s: no %s" % (role, pat.strip(":@ "))) if pat in log(role) else None
    finally:
        coop.kill_all()
    print("%s %s" % (which, "PASS" if not bad else "FAIL: " + "; ".join(bad)))
    sys.exit(1 if bad else 0)
