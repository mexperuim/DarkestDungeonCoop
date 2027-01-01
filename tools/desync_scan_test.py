"""Do desync_scan.py and the log keeper see what they must? Made-up logs, no game, seconds.

    python tools\\desync_scan_test.py
"""
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import all_tests  # noqa: E402
import desync_scan  # noqa: E402

START = 'AREA DUMP (x) "rooP" battle IGNITED here -- obj=0'
HIT = "DECISION #%d [ATTACK] rng=%d  Painel (HERO) uses skill id=7"
LOAD = "rejoin requested: a desync fix was requested"
TAKEN = "turn dice: the loaded fight's dice now stand where the host's stood (fight dice 1 -> 2, second dice 3 -> 4)"
UNITS = "units: action 0, turn of 7: 7=22.00/%s/0/0/0/b3:%s/d0:00000000@%s 2=23.00/10.00/0/0/0/b2:11111111/d0:00000000@10.007"
CASES = [       # what, the host's lines, the guest's lines, the kinds that must be found
    ("the same", [START, HIT % (1, 5)], [START, HIT % (1, 5)], []),
    ("other dice", [START, HIT % (1, 5)], [START, HIT % (1, 6)], ["dice at decision differs"]),
    ("a mended value", [START], [START, "DESYNC @1: corrected guid=2 hp 3.0 -> 4.0 (the host's is authoritative)"], ["fight value corrected"]),
    ("a load in mid-fight", [START], [START, "rejoin requested: a desync fix was requested"], ["save loaded in mid-fight"]),
    ("a load before the fight", [START], ["rejoin requested: a desync fix was requested", START], []),
    ("a stall on the host", [START, "STALL: Painel's turn cannot arrive"], [START], ["stall"]),
    ("first turn's second dice", [START], [START, "turn dice: first shared value of the second dice for this fight (here 1, host's 2)"], []),
    ("first turn, fight dice", [START], [START, "turn dice: this machine's dice had drifted before turn 0's start (decision 0) -- rolling bleed, blight and Death's Door from the host's (fight dice 1 -> 2, second dice 1 -> 1)"], ["turn dice differ"]),
    ("later dice", [START], [START, "turn dice: this machine's dice had drifted before turn 0's start (decision 8) -- x"], ["turn dice differ"]),
    ("a mod missing", [START, "STATS guid=1 AB8=350.000"], [START, "STATS guid=1 AB8=200.000"], ["walking speed (a mod's value) of hero differs"]),
    ("a mod not found", [START], ["mods: NOT LOADED here: 946034275 (Steam) -- x", START], ["mods not loaded"]),
    ("fewer mods", ["mods: this game loaded the campaign with 26 of its 26 mod(s), 900 file(s) in all", START],
     ["mods: this game loaded the campaign with 24 of its 24 mod(s), 800 file(s) in all", START], ["loaded mods differs"]),
    ("a camp while loading", [START], ["camp: the host is camping and this side's campfire did not open (this game had only just loaded the dungeon) -- x"], []),
    ("another camp", [START], ["camp: the host is camping and this side's campfire did not open (the camp check disagreed) -- x"], ["camp differs"]),
    ("a turn loaded half-way", [START, UNITS % ("5.00", "A", "9.0")], [START, LOAD, START, TAKEN, UNITS % ("5.00", "A", "9.0")], ["save loaded in mid-fight"]),
    ("... other stress after it", [START, UNITS % ("5.00", "A", "9.0")], [START, TAKEN, UNITS % ("6.00", "A", "9.0")], ["units differs", "loaded fight differs"]),
    ("... other buffs after it", [START, UNITS % ("5.00", "A", "9.0")], [START, TAKEN, UNITS % ("5.00", "B", "9.0")], ["units differs", "loaded fight differs"]),
    ("... other turn order after it", [START, UNITS % ("5.00", "A", "9.0")], [START, TAKEN, UNITS % ("5.00", "A", "8.0")], ["units differs", "loaded fight differs"]),
    ("... nothing to compare", [START], [START, TAKEN], ["turn taken over without proof"]),
    ("... twice in one fight", [START, UNITS % ("5.00", "A", "9.0")], [START, TAKEN, UNITS % ("5.00", "A", "9.0"), START, TAKEN, UNITS % ("5.00", "A", "9.0")], ["turn taken over twice"]),
    ("... again after a second load", [START, UNITS % ("5.00", "A", "9.0")], [START, LOAD, START, TAKEN, UNITS % ("5.00", "A", "9.0"), LOAD, START, TAKEN, UNITS % ("5.00", "A", "9.0")], ["save loaded in mid-fight"]),
    ("... twice after one load", [START, UNITS % ("5.00", "A", "9.0")], [START, LOAD, START, TAKEN, UNITS % ("5.00", "A", "9.0"), TAKEN, UNITS % ("5.00", "A", "9.0")], ["save loaded in mid-fight", "turn taken over twice"]),
    ("other dice after a load", [START, HIT % (3, 5)], [START, LOAD, START, HIT % (3, 6)], ["save loaded in mid-fight", "dice at decision differs"]),
    ("a used trap still there", ["map tiles (host, entered) coOP: 0 7:2F 0 0"], ["map tiles (guest, entered) coOP: 0 7:2F 4 0"], ["hallway holds other things"]),
    ("the same hallway", ["map tiles (host, entered) coOP: 0 1 0"], ["map tiles (guest, entered) coOP: 0 1 0"], []),
    ("clean end", [START, "battle over -- x, snapshots checked 9 with 0 disagreement(s)"], [START], []),
]


def write(path, texts):
    with open(path, "w", encoding="utf-8") as f:
        f.writelines("[12:00:%02d.000] %s\n" % (i, x) for i, x in enumerate(texts))


def main():
    wrong = []
    with tempfile.TemporaryDirectory() as d:
        for i, (what, host, guest, want) in enumerate(CASES):
            s = os.path.join(d, "c%d" % i)
            os.makedirs(s)
            write(os.path.join(s, "host.log"), host)
            write(os.path.join(s, "guest.log"), guest)
            got = list(desync_scan.summary(desync_scan.session(s)[0]))
            if got != want:
                wrong.append("%s: %s, not %s" % (what, got, want))
        # the keeper: an old log is left out; a game that starts twice leaves two logs
        live = [os.path.join(d, "h.log"), os.path.join(d, "g.log")]
        write(live[0], ["old"])
        k = all_tests.LogKeeper(os.path.join(d, "kept"))
        k.files = [(live[0], "host", "host"), (live[1], "guest", "guest")]
        k.at = {p: [k.head(p), os.path.getsize(p) if os.path.exists(p) else 0, None] for p in live}
        k.look()
        for run in ("first", "second"):
            write(live[0], [run + " host"])
            k.look()
            write(live[1], [run + " guest", START])
            k.look()
        write(live[1], ["guest restarted", START, "STALL: x"])
        k.look()
        kept = sorted(os.path.relpath(os.path.join(r, f), k.folder).replace("\\", "/") for r, _, fs in os.walk(k.folder) for f in fs)
        if kept != ["01/guest.log", "01/host.log", "02/guest.log", "02/guest_again2.log", "02/host.log"]:
            wrong.append("the keeper kept %s" % kept)
        if [x[0] for x in all_tests.desyncs("x", k.folder)[0]] != ["stall"]:
            wrong.append("the stall in the restarted game was not found")
    for w in wrong:
        print("WRONG " + w)
    print("%s -- %d cases" % ("FAIL" if wrong else "PASS", len(CASES) + 2))
    return bool(wrong)


if __name__ == "__main__":
    sys.exit(main())
