"""Does check_fight.py see what it must? Small made-up logs, a second, no game.

    python tools\\check_fight_test.py
"""
import os
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
START = "AREA DUMP (x) \"rooP\" battle IGNITED here -- obj=0  battle live=1  state=8"
OVER = "battle over -- controller table cleared (4 actors), decision clock now 2, snapshots checked 2 with 0 disagreement(s)"
JOIN = "rejoin requested: host is in the raid"
FIX = "rejoin requested: a desync fix was requested"
STALL = "STALL: Painel's turn cannot arrive"


def hit(n, skill=7):
    return "DECISION #%d [attack] Painel (hero) uses skill id=%d" % (n, skill)


GOOD = [START, hit(1), hit(2), OVER]
# what, host's lines, guest's lines, options, must it pass?
CASES = [
    ("the same fight", GOOD, [FIX, JOIN] + GOOD, [], True),
    ("another decision", GOOD, [START, hit(1), hit(2, 9), OVER], [], False),
    ("a decision the host never made", GOOD, [START, hit(1), hit(2), hit(3), OVER], [], False),
    ("a stall", [START, hit(1), STALL, OVER], GOOD, [], False),
    ("the save loaded during the fight", GOOD, [START, hit(1), FIX, hit(2), OVER], [], False),
    ("disagreeing snapshots", GOOD, GOOD[:-1] + [OVER.replace("with 0", "with 3")], [], False),
    ("no end", GOOD[:-1], GOOD[:-1], [], False),
    ("no end, and none expected", GOOD[:-1], GOOD[:-1] + [hit(3)], ["--unfinished"], True),
    ("unfinished and different", GOOD[:-1], [START, hit(1, 9), hit(2)], ["--unfinished"], False),
    ("no logs", [], [], [], False),
]


def main():
    wrong = 0
    with tempfile.TemporaryDirectory() as d:
        for what, host, guest, options, good in CASES:
            paths = []
            for name, lines in (("host.log", host), ("guest.log", guest)):
                paths.append(os.path.join(d, name))
                with open(paths[-1], "w", encoding="utf-8") as f:
                    f.writelines("[12:00:%02d.000] %s\n" % (i, x) for i, x in enumerate(lines))
            r = subprocess.run([sys.executable, os.path.join(HERE, "check_fight.py")] + paths + options, capture_output=True, text=True)
            if (r.returncode == 0) != good:
                wrong += 1
                print("WRONG %s: %s" % (what, r.stdout + r.stderr))
    print("%s -- %d of %d cases judged right" % ("FAIL" if wrong else "PASS", len(CASES) - wrong, len(CASES)))
    return bool(wrong)


if __name__ == "__main__":
    sys.exit(main())
