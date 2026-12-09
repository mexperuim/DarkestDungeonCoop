"""Test setups: exact starting saves made from a save point by editing values in place.

    python tools\\setups.py --list            what there is
    python tools\\setups.py <name>            build it (Documents\\Darkest\\DDCoop\\savepoints\\setup_<name>)
    coop.py session --setup <name> ...        build it and start the host from it (guests get it
                                              over the connection, as with --seed)

Made 2026-12-09 (user: Menace-style setups instead of luck, route hacks and hand-patched save
points). A setup only changes values the game itself writes (HP, stress, gold, counts), only in
place -- same size, so nothing else in the file moves. Test-only: nothing here ships.
"""
import os
import shutil
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dsave  # noqa: E402

DEV = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REPO_POINTS = os.path.join(DEV, "testsaves", "savepoints")
USER_POINTS = os.path.join(os.environ.get("USERPROFILE", ""), "Documents", "Darkest", "DDCoop",
                           "savepoints")


class Save:
    """One save file, edited in memory and written back once."""

    def __init__(self, path):
        self.path = path
        self.buf = bytearray(open(path, "rb").read())
        self.tree = dsave.parse(bytes(self.buf), 0, path)

    def save(self):
        open(self.path, "wb").write(self.buf)
        dsave.parse(bytes(self.buf), 0, self.path)   # still a save the decoder reads


def party_ids(point):
    """The roster ids of the expedition's heroes, in party order (raid: party/heroes)."""
    t = dsave.load(os.path.join(point, "persist.raid.json"))
    f = dsave.find(t, "heroes")[0]
    pad = (-f["vstart"]) % 4
    raw = f["raw"][pad:]
    n = struct.unpack_from("<i", raw)[0]
    return [struct.unpack_from("<i", raw, 4 + 4 * i)[0] for i in range(n)]


def heroes(roster):
    """{roster id: (name, the hero's nested save tree)} from persist.roster.json."""
    out = {}
    for entry in dsave.find(roster.tree, "heroes")[0]["children"]:
        for f in dsave.find(entry, "raw_data"):
            inner = dsave.nested(f)
            if inner:
                out[int(entry["name"])] = (dsave.value(dsave.find(inner, "name")[0]), inner)
    return out


def set_hero_number(roster, hero_tree, field, value, kind):
    hits = dsave.find(hero_tree, field)
    if not hits:
        raise SystemExit("setup: no %s in that hero's save" % field)
    dsave.write_number(roster.buf, hits[0], value, kind)


# --- the setups ----------------------------------------------------------------------------------

def set_party(point, field, value, kind, what):
    """Every hero in the expedition's party: field = value (a 4-byte float or int, in place)."""
    roster = Save(os.path.join(point, "persist.roster.json"))
    by_id = heroes(roster)
    for hid in party_ids(point):
        name, tree = by_id[hid]
        set_hero_number(roster, tree, field, value, kind)
        print("setup: %s %s" % (name, what))
    roster.save()


def deathsdoor(point):
    """The Cove party at 1 HP: the first hit (a fight, or the coNO Lurker trap) puts a hero at
    Death's Door -- on every game, since the guests load the host's campaign."""
    set_party(point, "current_hp", 1.0, "f", "at 1 HP")


def stress95(point):
    """The Cove party at 99 stress: the first stress in a fight makes a resolve check (affliction
    or virtue). Replaces the hand-made testsaves/savepoints/stress95."""
    set_party(point, "m_Stress", 99.0, "f", "at 99 stress")


SETUPS = {
    # name: (base save point, edit, what it is for)
    "deathsdoor": ("beginning_dungeon", deathsdoor,
                   "the Cove party at 1 HP: Death's Door on the first hit, in or out of a fight"),
    "stress95": ("beginning_dungeon", stress95,
                 "the Cove party at 99 stress: resolve checks (affliction or virtue) in the first fight"),
}


def point_dir(name):
    for root in (USER_POINTS, REPO_POINTS):
        d = os.path.join(root, name)
        if os.path.isdir(d):
            return d
    raise SystemExit("no save point called %s" % name)


def build(name):
    """Make savepoints\\setup_<name> afresh from its base and return its name, for --seed."""
    if name not in SETUPS:
        raise SystemExit("unknown setup %s (python tools\\setups.py --list)" % name)
    base, edit, _ = SETUPS[name]
    out_name = "setup_" + name
    out = os.path.join(USER_POINTS, out_name)
    if os.path.isdir(out):
        shutil.rmtree(out)
    shutil.copytree(point_dir(base), out)
    edit(out)
    return out_name


def main(argv):
    if len(argv) < 2 or argv[1] == "--list":
        for n, (base, _, note) in SETUPS.items():
            print("%-12s from %-18s %s" % (n, base, note))
        return 0
    print("built %s" % os.path.join(USER_POINTS, build(argv[1])))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
