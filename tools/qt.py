"""Quick tests: short, single-goal co-op tests fired back to back.

    python tools\\qt.py inv_host inv_guest          these, one after another
    python tools\\qt.py --group smoke               a named group (see --list)
    python tools\\qt.py --list

Every test is ONE thing: a start (a save point, or the walk to the first Cove fight),
the [diag] switches that make the thing happen in-process, and the log lines that
prove it. It ends the moment it is decided -- every PASS line seen, or any failure
line (desync, stall, exception, a FAULTED engine call, a crash dump) -- not after a
whole fight or a fixed wait. Logs: research\\qt_<date>\\<HHMM>_<test>\\; one line per
test on screen and in research\\qt_<date>\\summary.txt.

Adding a test = one Test(...) entry below. Prefer a save point standing next to the
thing over a walk; prefer a [diag] switch that DOES the thing over waiting for it.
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
# Which install sits in which seat comes from the installs' own ddcoop.ini ([coop]
# harness_seat / role), as coop.py reads it -- never a fixed list (2026-12-29: the
# first guest moved off DarkestDungeon, which is also the developer's own Steam install).
SEATS = shot.installs_by_role()
INSTALL_OF = {r: os.path.basename(SEATS[r]) for r in ("host", "guest", "guest2", "guest3")
              if r in SEATS}
LOGS = {r: os.path.join(SEATS[r], "_windows", "win64",
                        "ddcoop-%s.log" % ("host" if r == "host" else "guest"))
        for r in INSTALL_OF}
OUT = os.path.join(DEV, "research", "qt_" + time.strftime("%Y-%m-%d"))
AI = "hero_ai=2,test_walk_speed=600"

# Lines that end ANY test as a failure, unless the test lists them in `allow`.
FAIL = {
    "desync": r"DESYNC @",
    "stall": r"STALL:",
    "exception": r"raised an exception",
    "faulted": r"FAULTED",
    "never-started": r"never finished starting up|never connected|never reached the raid",
}


class Test:
    def __init__(self, name, note, start="session", teams="HHM", host="", guests="",
                 first_guest="", only_guest2="", seed=None, passes=(), allow=(), budget=240,
                 post=None, setup=None, host_input=()):
        self.name, self.note, self.start, self.teams = name, note, start, teams
        self.host, self.guests, self.first_guest, self.only_guest2 = host, guests, first_guest, only_guest2
        self.seed, self.passes, self.allow, self.budget, self.post = seed, passes, allow, budget, post
        self.players = len(teams)
        self.setup = setup   # tools\setups.py: an exact starting save, built per run
        # (seconds to wait, remote-input line) played on the host once the session is
        # ready, as a player's mouse would -- the guests get it as the host's input
        self.host_input = host_input

    def roles(self):
        return ["host", "guest", "guest2", "guest3"][:self.players]

    def command(self):
        tool = "cove_walk.py" if self.start == "fight" else "coop.py"
        cmd = [PY, os.path.join(HERE, tool)] + ([] if self.start == "fight" else ["session"])
        cmd += {3: ["--three"], 4: ["--four"]}.get(self.players, [])
        cmd += ["--teams", self.teams, "--no-shot"]
        if self.seed:
            cmd += ["--seed", self.seed]
        if self.setup:
            cmd += ["--setup", self.setup]
        host = ",".join(x for x in (AI, self.host) if x)
        guests = ",".join(x for x in (AI, self.guests) if x)
        cmd += ["--host-flags", host, "--guest-flags", guests]
        if self.first_guest:
            cmd += ["--first-guest-flags", self.first_guest]
        if self.only_guest2:   # that player alone (not --first-guest-flags: that one is
            cmd += ["--guest2-flags", self.only_guest2]   # ON for guest 1, 0 for the rest)
        return cmd


# --- post checks: run on the copied logs once the test is decided ------------------

def guid_pairs(host_lines, guest_lines):
    """Pair the two games' numbering from the DECISIONs both logged (same # and the
    same target list length). A clean fight gives a one-to-one map."""
    dec = re.compile(r"DECISION #(\d+) .*?on \d+ target\(s\): (.*)")

    def table(lines):
        t = {}
        for l in lines:
            m = dec.search(l)
            if m:
                t[m.group(1)] = re.findall(r"guid=(\d+)", m.group(2))
        return t
    h, g = table(host_lines), table(guest_lines)
    pairs = {}
    for n, gl in g.items():
        if n in h and len(h[n]) == len(gl):
            for a, b in zip(gl, h[n]):
                pairs.setdefault(a, set()).add(b)
    return pairs, h, g


def check_monster_picks(d):
    """Every player-style monster pick (test_monster_pick) landed on the unit picked,
    on every game. The host numbers units differently: compared through the pairs."""
    logs = {r: open(os.path.join(d, r + ".log"), encoding="utf-8", errors="replace").readlines()
            for r in ("host", "guest", "guest2") if os.path.exists(os.path.join(d, r + ".log"))}
    pick = re.compile(r"DEVELOPER TEST -- (.+?) plays skill \d+ \((.*?)\) on (?:the hero|its ally) "
                      r"(.+?) at rank -?\d+ \(guid=(\d+)\)")
    dec = re.compile(r"DECISION #(\d+) \[\w+\] rng=\d+\s+(.+?) \(monster\) uses")
    pending, picks = None, []
    for l in logs["guest2"]:
        m = pick.search(l)
        if m:
            pending = m.groups()
            continue
        dm = dec.search(l)
        if dm and pending and dm.group(2) == pending[0]:
            picks.append((dm.group(1), pending))
            pending = None
    bad = []
    for role in ("host", "guest"):
        pairs, other, g2 = guid_pairs(logs[role], logs["guest2"]) if role == "host" else \
            (None,) + guid_pairs(logs["guest"], logs["guest2"])[1:]
        for n, (who, skill, name, g) in picks:
            want = pairs.get(g, {g}) if pairs is not None else {g}
            if len(want) != 1:
                bad.append("%s numbers %s two ways" % (role, name))
            got = other.get(n, [])
            if not (want & set(got)):
                bad.append("#%s %s %s on %s: %s hit %s" % (n, who, skill, name, role, got))
    if len(picks) < 3:
        bad.append("only %d pick(s) played" % len(picks))
    return (not bad), "%d picks, %s" % (len(picks), "; ".join(bad) or "all on target everywhere")


def check_fight_logs(d):
    host = os.path.join(d, "host.log")
    bad = []
    for q in sorted(glob.glob(os.path.join(d, "guest*.log"))):
        r = subprocess.run([PY, os.path.join(HERE, "check_fight.py"), host, q], capture_output=True,
                           text=True, errors="replace")
        if not re.search(r"^PASS\s+the fight played out the same", r.stdout, re.M):
            bad.append(os.path.basename(q))
    return (not bad), "check_fight " + ("PASS" if not bad else "FAIL on " + ",".join(bad))


def check_shared_logs(d):
    """Shared logs: every game holds the others' logs, nothing private in them; the
    flooding player was cut short and could not write in another player's name; the bug
    report holds everyone's logs, masked."""
    import zipfile
    time.sleep(3)
    bad, sizes = [], []
    me = {"host": 1, "guest": 2, "guest2": 3}
    secrets = {"203.0.113.7", "2001:db8::1", "fe80::1", "76561190000000001", "some.one@example.com",
               os.environ["USERPROFILE"], os.environ["USERNAME"], os.environ["COMPUTERNAME"]}
    for r in me:
        ini = open(os.path.join(os.path.dirname(LOGS[r]), "ddcoop.ini"), errors="replace").read()
        secrets |= {v.strip() for v in re.findall(r"(?mi)^(?:password|invite_code|steam_invite_code)\s*=\s*(\S+)", ini)}

    def private(name, text):
        low = text.lower()
        if not name.endswith(("ddcoop.ini", ".prev")) and re.search(r"m.{1,3}ller-.{1,2}apek|b.{1,2}ro pc", low):
            bad.append(name + " shows a name with other letters")
        for s in secrets:
            if s and re.search(r"(?<![0-9a-z_])%s(?![0-9a-z_])" % re.escape(s.lower()), low):
                bad.append("%s shows a private detail (%s...)" % (name, s[:3]))
        if "shared" in name and re.search(r"[\x00-\x08\x0b-\x1f]", text.replace("\r\n", "\n")):
            bad.append("%s holds control characters" % name)

    for r, own in me.items():
        side = "host" if r == "host" else "guest"
        for n in {1, 2, 3} - {own}:
            leaf = "ddcoop-shared-%s-player%d.log" % (side, n)
            try:
                text = open(os.path.join(os.path.dirname(LOGS[r]), leaf), encoding="utf-8",
                            errors="replace", newline="").read()
            except OSError:
                bad.append("%s has no %s" % (r, leaf))
                continue
            open(os.path.join(d, r + "-" + leaf), "w", encoding="utf-8", newline="").write(text)
            sizes.append(len(text) // 1024)
            private(r + "/" + leaf, text)
            if n != 3 and ("TEST secrets" not in text or "own=127.0.0.1 END" not in text or
                           "time=12:34:56.789 names=[<home>][<home>][<user>][<pc>][<home>][<home>][<user>][<pc>] "
                           "name=Raid::MoveToArea" not in text):
                bad.append("%s/%s lacks the test line, or too much of it is masked" % (r, leaf))
            if n != 3 and "<junk>" in text:
                bad.append("%s/%s: the flooding player wrote in Player %d's name" % (r, leaf, n))
            if n == 3 and "<junk>" not in text:
                bad.append("%s/%s: the flood test did not arrive" % (r, leaf))
            if len(text) > 1500 * 1024:
                bad.append("%s/%s: the flood was not cut (%d KB)" % (r, leaf, len(text) // 1024))
    log = open(LOGS["host"], encoding="utf-8", errors="replace").read()
    if "sends far more log than it should" not in log:
        bad.append("the host never cut the flood")
    m = re.search(r"bug report: saved (.+?\.zip) \(", log)
    if not m:
        bad.append("no bug report")
    else:
        z = zipfile.ZipFile(m.group(1))
        names = z.namelist()
        for want in ("ddcoop-host.log", "ddcoop-shared-host-player2.log", "ddcoop-shared-host-player3.log"):
            if want not in names:
                bad.append("the bug report lacks " + want)
        for n in names:
            private("bug report/" + n, z.read(n).decode("utf-8", "replace"))
        z.close()
        os.replace(m.group(1), os.path.join(d, "bug-report.zip"))
    return (not bad), "; ".join(bad) or "6 shared logs (%s KB) and the bug report, nothing private" % \
        "/".join(map(str, sizes))


# --- the tests ----------------------------------------------------------------------

INV_MATCH = r"inventory layout: .*matches the host's now"
TESTS = [
    Test("shared_logs", "each game keeps the others' logs, masked; a player that floods the host with "
         "junk is cut short; the bug report holds everyone's logs",
         host="test_shared_log=1", first_guest="test_shared_log=1", only_guest2="test_shared_log=2",
         passes=[("host", r"log sharing: TEST bug report saved"), ("guest", r"log sharing: TEST secrets"),
                 ("guest2", r"log sharing: TEST flood over")], budget=180, post=check_shared_logs),
    Test("inv_host", "the host moves items in the party inventory; every guest's follows",
         host="test_inventory_shuffle=1",
         passes=[("host", r"inventory layout: TEST -- moved"), ("guest", INV_MATCH, 0), ("guest2", INV_MATCH, 0)],
         budget=180),
    Test("inv_guest", "a guest moves items in its own inventory; it snaps back to the host's",
         first_guest="test_inventory_shuffle=1",
         passes=[("guest", r"inventory layout: TEST -- moved"), ("guest", INV_MATCH, 0)], budget=180),
    Test("fight", "3 players HHM, the first Cove fight played by the hero AI, same on every game",
         start="fight", passes=[("host", r"battle over")], budget=420, post=check_fight_logs),
    Test("skill_swap", "the host swaps one of the lead hero's equipped skills before the first fight "
         "(the game's own toggle); every guest gets the same skills (SkillSelect, protocol 63), then the fight",
         start="fight", host="test_skill_swap=1",
         passes=[("host", r"skills: TEST -- swapped"), ("guest", r"now has the host's skills here too"),
                 ("guest2", r"now has the host's skills here too"), ("host", r"battle over")], budget=420,
         post=check_fight_logs),
    Test("hero_move", "a guest's heroes only ever move one rank; the other games get those moves through "
         "the engine's own picker (an afflicted hero's turn) and still count and roll the same", start="fight",
         host="hero_picker=1", first_guest="hero_swap=1,hero_ai=0", only_guest2="hero_picker=1",
         passes=[("guest", r"moves from rank \d to rank \d \(test\)"),
                 ("host", r"HERO SEAM: guid=\d+ moves to rank"), ("host", r"battle over")],
         budget=600, post=check_fight_logs),
    Test("move_refused", "a guest's heroes only move, in a party at 99 stress: an afflicted ally refuses to make "
         "room; it refuses on every game, and the hero's next move that turn counts", start="fight",
         setup="stress95", first_guest="hero_swap=1,hero_ai=0",
         passes=[("guest", r"the move was refused"), ("host", r"the move was refused"),
                 ("guest2", r"the move was refused"), ("host", r"battle over")],
         budget=1100, post=check_fight_logs),
    Test("deathsdoor", "setup deathsdoor (the Cove party at 1 HP, tools/setups.py): every game starts the "
         "first fight with the edited save; heroes at Death's Door, same on every game",
         start="fight", setup="deathsdoor",
         passes=[("host", r"HERO AI: \w+ \(1 hp\)"), ("guest", r"HERO AI: \w+ \(1 hp\)"),
                 ("host", r"battle over")], budget=420, post=check_fight_logs),
    Test("stress95", "setup stress95 (the Cove party at 99 stress): the first fight's stress makes "
         "resolve checks, rolled from the host's dice on every game", start="fight", setup="stress95",
         passes=[("host", r"battle over")], budget=420, post=check_fight_logs),
    Test("monster_ally", "the Monsters player's panel prefers skills aimed at its own allies (the "
         "Pelagic Guardian's guard); they land on monsters, the same on every game",
         start="fight", only_guest2="auto_monsters=0,panel_autoplay=1,panel_autoplay_ally=1",
         passes=[("guest2", r"panel autoplay: .* picking ally skill"), ("host", r"battle over")],
         budget=420, post=check_fight_logs),
    Test("monster_pick", "the Monsters player picks targets like a player (incl. guards); every "
         "game hits the unit picked", start="fight", only_guest2="test_monster_pick=1,auto_monsters=0",
         passes=[("host", r"battle over")], budget=420, post=check_monster_picks),
    Test("item_outside", "a guest uses Dog Treats outside a fight; the host does it for everyone",
         setup="hound", first_guest="test_item_outside=dog_treats,fight_item_hero=Buci",
         passes=[("guest", r"item sync: TEST -- tried dog_treats"), ("guest2", r"item sync: used dog_treats")],
         budget=180),
    Test("item_refused", "a guest's Dog Treats request the host refuses (test flag): the host tells "
         "that guest, whose hero says why (ItemRefused, protocol 62)",
         setup="hound", host="test_refuse_items=1", first_guest="test_item_outside=dog_treats,fight_item_hero=Buci",
         passes=[("host", r"item sync: TEST -- refusing dog_treats from Player 2"),
                 ("guest", r"say: \"Couldn't use dog treats: we have none left\.\" shown")],
         budget=180),
    Test("item_not_mine", "a guest tries Dog Treats on a hero the host plays: its own game refuses, "
         "and the hero says why", setup="hound",
         first_guest="test_item_outside=dog_treats,fight_item_hero=Reynauld",
         passes=[("guest", r"say: \"Couldn't use dog treats: I'm not your hero\.\" shown")], budget=180),
    Test("foreign_move", "a guest sends one move for a unit it does not own; the host refuses it "
         "(security: the ownership check fires) and the fight goes on", start="fight",
         first_guest="test_foreign_move=1",
         passes=[("guest", r"DEVELOPER TEST -- sent a move for unit"),
                 ("host", r"net: REFUSED a move from Player \d+ for unit 2147483632"),
                 ("host", r"battle over")], budget=420),
    Test("steam_invite", "guests join through Steam with the host's invite code (not its password); "
         "one Steam account, the Steam bridge self-test", host="steam_self_test=1,steam_test_invite_code=INVT-TEST-0001",
         guests="steam_self_test=1,steam_test_join=1,test_password=INVT-TEST-0001",
         passes=[("host", r"gave the right Steam invite code"),
                 ("guest", r"the host accepted the password")], budget=240),
    Test("invite_direct", "the Steam invite code does NOT open a direct-IP join: the host turns that "
         "guest away", host="steam_test_invite_code=INVT-TEST-0001", first_guest="test_password=INVT-TEST-0001",
         passes=[("host", r"gave the wrong password -- turned away"),
                 ("guest", r"WRONG PASSWORD")], allow=("never-started",), budget=180),
    Test("embark_behind", "Hamlet: the host picks 3 heroes and answers 'continue without a full "
         "contingent?'; every guest moves on with it, no click needed", seed="hamlet",
         host_input=[(12, "click 640 673"), (4, "drag 733 615 1100 400"), (4, "click 640 673"),
                     (4, "click 660 390")],
         passes=[("guest", r"host answered its Embark warning"),
                 ("guest", r"on the quest map and the host's on the provisions -- pressing", 0),
                 ("guest", r"same screen as the host's again", 1),
                 ("guest2", r"on the quest map and the host's on the provisions -- pressing"),
                 ("guest2", r"same screen as the host's again", 3)]),
    Test("hamlet_ignored_click", "Hamlet: a host click its own game ignores (mclick) sends the guests to "
         "the estate map alone; the host's next click parts them, its Embark brings them back",
         seed="hamlet",
         host_input=[(12, "mclick 640 673"), (4, "move 300 660"), (0, "move 330 672"),
                     (0, "click 335 673"), (4, "click 640 673")],
         passes=[("guest", r"this game shows the quest map and the host's shows the town view"),
                 ("guest2", r"this game shows the quest map and the host's shows the town view"),
                 ("host", r"Player 2 follows the host's screen again"),
                 ("host", r"Player 3 follows the host's screen again")], budget=180),
    Test("embark", "Hamlet: embark with a warning; guests follow the host's answer", seed="hamlet",
         host="test_embark_warning=1", guests="test_embark_warning=1",
         passes=[("guest", r"hamlet: the host's Embark gave this game a warning|Embark warning .* was not shown"),
                 ("guest2", r"hamlet: the host's Embark gave this game a warning|Embark warning .* was not shown")],
         budget=180),
]

# A slow connection: every message each game sends waits this long (one way), a little
# unevenly. Real internet play is 20-150 ms; the long ones make rare orders of events common.
for _ms in (300, 1000, 2000, 4000):
    _lag = "test_lag_ms=%d,test_jitter_ms=%d" % (_ms, _ms // 4)
    TESTS.append(Test("lag%d" % _ms, "a fight where every message takes %.1f s; it plays the same on every game" % (_ms / 1000),
                      start="fight", teams="HHH", host=_lag, guests=_lag,
                      passes=[("host", r"battle over"), ("guest", r"battle over"), ("guest2", r"battle over")],
                      budget=900, post=check_fight_logs))
    TESTS.append(Test("glag%d" % _ms, "the same, but only the guests' messages are slow",
                      start="fight", teams="HHH", host="test_lag_ms=0,test_jitter_ms=0", guests=_lag,
                      passes=[("host", r"battle over"), ("guest", r"battle over"), ("guest2", r"battle over")],
                      budget=900, post=check_fight_logs))
GROUPS = {
    "smoke": ["inv_host", "fight"],
    "inventory": ["inv_host", "inv_guest", "item_outside"],
    "security": ["foreign_move", "steam_invite", "invite_direct"],
    "setups": ["deathsdoor", "stress95"],
    "lag": ["lag300", "lag1000", "lag2000", "lag4000"],
    "regress": [t.name for t in TESTS if "lag" not in t.name],
}

DEV_INSTALLS = ["DarkestDungeon", "DarkestDungeon2"] + ["DarkestDungeon%d" % i for i in range(3, 9)]
TEST_KEY = re.compile(r"^\s*(test_\w+|hero_(?:swap|pass|picker)|steam_\w+|fight_item\w*|draw_callers)\s*=", re.I)


def clean_inis():
    """Every test switch out of every dev ini: each test sets its own (a switch left
    behind rode into later runs once, 2026-12-07)."""
    for d in DEV_INSTALLS:
        p = os.path.join(COMMON, d, "_windows", "win64", "ddcoop.ini")
        if not os.path.exists(p):
            continue
        lines = open(p, encoding="utf-8", errors="replace").readlines()
        keep = [l for l in lines if not TEST_KEY.match(l)]
        if len(keep) != len(lines):
            open(p, "w", encoding="utf-8").writelines(keep)


def kill():
    subprocess.call([PY, os.path.join(HERE, "coop.py"), "kill"], stdout=subprocess.DEVNULL,
                    stderr=subprocess.DEVNULL)
    time.sleep(2)


def lines_since(path, since):
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return [l for l in f if l[1:13] >= since]
    except OSError:
        return []


def run(t, summary):
    if "steam_self_test=1" in t.host and not any(
            "steam.exe" in x.lower() for x in os.popen('tasklist /FI "IMAGENAME eq steam.exe" /NH')):
        # The Steam link needs the Steam client; without it the test can only time out.
        line = "%-13s %s %4ds  %s" % (t.name, "SKIP", 0, "Steam is not running (start Steam, signed in)")
        print("   " + line, flush=True)
        summary.write(time.strftime("%H:%M ") + line + "\n")
        summary.flush()
        return "SKIP"
    stamp = time.strftime("%H%M%S")
    d = os.path.join(OUT, "%s_%s" % (stamp, t.name))
    os.makedirs(d, exist_ok=True)
    kill()
    clean_inis()
    since = time.strftime("%H:%M:%S")
    t0 = time.time()
    print("[%s] %-13s %s" % (since, t.name, t.note), flush=True)
    harness = open(os.path.join(d, "harness.txt"), "w")
    proc = subprocess.Popen(t.command(), stdout=harness, stderr=subprocess.STDOUT)
    verdict, why = None, ""
    steps = list(t.host_input)
    step_at = None
    while verdict is None:
        time.sleep(1)
        if steps:
            if step_at is None and "session ready" in open(os.path.join(d, "harness.txt")).read():
                step_at = time.time() + steps[0][0]
            if step_at is not None and time.time() >= step_at:
                subprocess.call([PY, os.path.join(HERE, "coop.py"), "do", "host", steps.pop(0)[1]],
                                stdout=harness, stderr=subprocess.STDOUT)
                step_at = time.time() + steps[0][0] if steps else None
        logs = {r: lines_since(LOGS[r], since) for r in t.roles()}
        for r, ls in logs.items():
            for key, pat in FAIL.items():
                if key in t.allow:
                    continue
                hit = next((l for l in ls if re.search(pat, l)), None)
                if hit:
                    verdict, why = "FAIL", "%s on %s: %s" % (key, r, hit.strip()[15:140])
                    break
            if verdict:
                break
        if verdict:
            break
        # a pass is (role, pattern) or (role, pattern, k): seen at or after pass k's line
        seen_at, missing = [], []
        for ps in t.passes:
            r, p = ps[0], ps[1]
            after = seen_at[ps[2]] if len(ps) > 2 else ""
            at = next((l[1:13] for l in logs.get(r, []) if l[1:13] >= (after or "") and re.search(p, l)), None)
            if len(ps) > 2 and not after:
                at = None
            seen_at.append(at)
            if at is None:
                missing.append((r, p))
        if not missing:
            verdict = "PASS"
            break
        # A fight that stops moving: the host's last battle-state line is a minute old
        # while the fight is still on (no "battle over" yet). Fails in ~1 min instead of
        # running out the budget (2026-12-08: a test pick that never answered).
        hs = [l for l in logs.get("host", []) if "state -> bs_" in l or "battle over" in l]
        if hs and "battle over" not in hs[-1]:
            last = hs[-1][1:9]
            now_s = time.strftime("%H:%M:%S")
            age = (int(now_s[:2]) * 3600 + int(now_s[3:5]) * 60 + int(now_s[6:8])) -                   (int(last[:2]) * 3600 + int(last[3:5]) * 60 + int(last[6:8]))
            if age > 60:
                verdict, why = "FAIL", "the fight stopped moving at %s: %s" % (last, hs[-1].strip()[15:90])
                break
        rc = proc.poll()
        if rc not in (None, 0):
            verdict, why = "FAIL", "harness ended rc=%d (see harness.txt)" % rc
        elif not any("Darkest" in x for x in os.popen('tasklist /FI "IMAGENAME eq Darkest.exe" /NH')) \
                and time.time() - t0 > 60:
            verdict, why = "FAIL", "the games closed"
        elif time.time() - t0 > t.budget:
            verdict, why = "FAIL", "not decided in %d s; waiting for: %s" % (
                t.budget, ", ".join("%s /%s/" % m for m in missing))
    time.sleep(2)   # let the line after the deciding one land
    for r in t.roles():
        if os.path.exists(LOGS[r]):
            shutil.copy(LOGS[r], os.path.join(d, r + ".log"))
        for p in glob.glob(os.path.join(COMMON, INSTALL_OF[r], "_windows", "win64", "ddcoop-crash-*.dmp")):
            if os.path.getmtime(p) >= t0:
                shutil.copy(p, d)
                verdict, why = "FAIL", "crash dump on %s" % r
    if proc.poll() is None:
        proc.kill()
    harness.close()
    kill()
    if verdict == "PASS" and t.post:
        ok, msg = t.post(d)
        why = msg
        if not ok:
            verdict = "FAIL"
    line = "%-13s %s %4ds  %s" % (t.name, verdict, time.time() - t0, why)
    print("   " + line, flush=True)
    summary.write(time.strftime("%H:%M ") + line + "\n")
    summary.flush()
    return verdict


def main(argv):
    if "--list" in argv or len(argv) < 2:
        for t in TESTS:
            print("%-13s %s" % (t.name, t.note))
        for g, names in GROUPS.items():
            print("--group %-8s %s" % (g, " ".join(names)))
        return 0
    names = [a for a in argv[1:] if not a.startswith("--")]
    if "--group" in argv:
        g = argv[argv.index("--group") + 1]
        names = [n for n in names if n != g] + GROUPS[g]
    by = {t.name: t for t in TESTS}
    unknown = [n for n in names if n not in by]
    if unknown:
        print("unknown test(s): %s (see --list)" % ", ".join(unknown))
        return 2
    os.makedirs(OUT, exist_ok=True)
    res = []
    with open(os.path.join(OUT, "summary.txt"), "a") as summary:
        for n in names:
            try:
                res.append(run(by[n], summary))
            except Exception as e:  # noqa: BLE001
                kill()
                print("   %-13s ERROR %s" % (n, e), flush=True)
                summary.write("%-13s ERROR %s\n" % (n, e))
                res.append("ERROR")
    clean_inis()
    for p in glob.glob(os.path.join(os.environ.get("TEMP", ""), "ddcoop-shots")):
        shutil.rmtree(p, ignore_errors=True)
    skipped = res.count("SKIP")
    print("%d of %d PASS%s -- %s" % (res.count("PASS"), len(res) - skipped,
                                     " (%d skipped)" % skipped if skipped else "", OUT), flush=True)
    return 0 if res.count("PASS") == len(res) - skipped else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
