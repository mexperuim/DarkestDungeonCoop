"""Test setups: exact starting saves made from a save point by editing values in place.

    python tools\\setups.py --list            what there is
    python tools\\setups.py <name>            build it (Documents\\Darkest\\DDCoop\\savepoints\\setup_<name>)
    coop.py session --setup <name> ...        build it and start the host from it (guests get it
                                              over the connection, as with --seed)

Exact situations instead of luck and hand-patched save points. A setup only changes values the game itself writes (HP, stress, gold, counts), only in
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


def swap_party_member(point, old_id, new_id):
    """The party's hero old_id replaced by roster hero new_id, in the same slot (raid party/heroes)."""
    raid = Save(os.path.join(point, "persist.raid.json"))
    f = dsave.find(raid.tree, "heroes")[0]
    at, _ = dsave.number_at(f)                      # the count; the ids follow it
    n = struct.unpack_from("<i", raid.buf, at)[0]
    for i in range(n):
        if struct.unpack_from("<i", raid.buf, at + 4 + 4 * i)[0] == old_id:
            struct.pack_into("<i", raid.buf, at + 4 + 4 * i, new_id)
            raid.save()
            return
    raise SystemExit("setup: hero %d is not in the party" % old_id)


def rename_item(point, old, new):
    """A party-inventory stack of item old becomes item new (ids of the same length, in place)."""
    if len(old) != len(new):
        raise SystemExit("setup: %s -> %s changes the save's size" % (old, new))
    raid = Save(os.path.join(point, "persist.raid.json"))
    for f in dsave.find(raid.tree, "id"):
        if dsave.value(f) == old:
            at = f["abs"] + (-f["vstart"]) % 4 + 4      # past the string's length
            raid.buf[at:at + len(new)] = new.encode("latin-1")
            raid.save()
            return
    raise SystemExit("setup: no %s in the party's inventory" % old)


def hound(point):
    """The Cove party with Buci the Houndmaster in Painel's place, and Dog Treats for the holy
    water: Houndmaster skills and Dog Treats outside fights. Replaces the hand-made
    testsaves/savepoints/hound (byte for byte)."""
    swap_party_member(point, 7, 220)
    rename_item(point, "holy_water", "dog_treats")
    print("setup: Buci in Painel's place, Dog Treats for the holy water")


def string_hash(text):
    """The engine's id hash (h * 0x35 + c, 32 bits, signed as saved): town event ids are kept
    this way (checked 2026-12-29: the hamlet point's stage_coach_bonus_recruits, the_lights)."""
    h = 0
    for c in text.encode("latin-1"):
        h = (h * 0x35 + c) & 0xFFFFFFFF
    return h - (1 << 32) if h & 0x80000000 else h


def cove_event(point):
    """The Hamlet with this week's town event 'embark_party_buff_cove_buff' (the Cove party's
    embark buffs: resolve XP, damage): do those bonuses reach the first fight the same on every
    game? A 4-byte id the game writes itself, in place."""
    town = Save(os.path.join(point, "persist.town_event.json"))
    f = dsave.find(town.tree, "current_result_event_id")[0]
    dsave.write_number(town.buf, f, string_hash("embark_party_buff_cove_buff"), "i")
    town.save()
    print("setup: this week's town event is embark_party_buff_cove_buff")


def curio(name):
    """This curio in the first corridor (coNO, one step from the start room, no fight), where a
    discarded pack stood. The curio's id is a 4-byte value in the map, in place."""
    return lambda point: put_curio(point, name)


def put_curio(point, name):
    m = Save(os.path.join(point, "persist.map.json"))
    old = string_hash("discarded_pack")
    spots = {f["abs"]: f for area in dsave.find(m.tree, "coNO") for tile in dsave.find(area, "tile1")
             for f in dsave.find(tile, "curio_prop") if dsave.value(f) == old}
    if len(spots) != 1:
        raise SystemExit("setup: expected one curio in coNO, found %d" % len(spots))
    dsave.write_number(m.buf, list(spots.values())[0], string_hash(name), "i")
    m.save()
    print("setup: %s stands in coNO" % name)


def trap(point):
    """coNO's own trap (tile 6) moved to tile 1, where the curio stood -- one step from the start,
    known to the party like the curio was, so it can be disarmed."""
    m = Save(os.path.join(point, "persist.map.json"))
    area = dsave.find(m.tree, "coNO")

    def field(tile, name):
        return next(f for a in area for t in dsave.find(a, tile) for f in dsave.find(t, name))
    kind = dsave.value(field("tile6", "trap"))
    for name, value in (("content", 3), ("trap", kind), ("curio_prop", 0)):
        dsave.write_number(m.buf, field("tile1", name), value, "i")
    for name in ("content", "trap"):
        dsave.write_number(m.buf, field("tile6", name), 0, "i")
    m.save()
    print("setup: a known trap in coNO, one step in")


def hunger(point):
    """A hunger check on coNO's first tile (content 8, as the map has them), one step from the start."""
    m = Save(os.path.join(point, "persist.map.json"))
    tile = next(t for a in dsave.find(m.tree, "coNO") for t in dsave.find(a, "tile1") if dsave.find(t, "content"))
    for name, value in (("content", 8), ("curio_prop", 0)):
        dsave.write_number(m.buf, dsave.find(tile, name)[0], value, "i")
    m.save()
    raid = Save(os.path.join(point, "persist.raid.json"))       # no check in the first rooms after a meal
    dsave.write_number(raid.buf, dsave.find(raid.tree, "hunger_room_buffer")[0], 0, "i")
    raid.save()
    print("setup: a hunger check in coNO, one step in")


def stress_trap(point):
    """The party a step from an affliction (stress95) and a trap that adds stress in its way."""
    stress95(point)
    trap(point)


SETUPS = {
    # name: (base save point, edit, what it is for)
    "deathsdoor": ("beginning_dungeon", deathsdoor,
                   "the Cove party at 1 HP: Death's Door on the first hit, in or out of a fight"),
    "stress95": ("beginning_dungeon", stress95,
                 "the Cove party at 99 stress: resolve checks (affliction or virtue) in the first fight"),
    "hound": ("beginning_dungeon", hound,
              "Buci the Houndmaster in the Cove party, with Dog Treats"),
    "stress_trap": ("beginning_dungeon", stress_trap, "95 stress and a trap one step from the start"),
    "trap": ("beginning_dungeon", trap, "a known trap one step from the start"),
    "hunger": ("beginning_dungeon", hunger, "a hunger check one step from the start"),
    "altar": ("beginning_dungeon", curio("altar_of_light"), "a curio with a sure effect one step from the start"),
    "stash": ("beginning_dungeon", curio("secret_stash"), "a curio with a window and sure loot"),
    "crate": ("beginning_dungeon", curio("crate"), "a curio without a window, mostly loot"),
    "cove_event": ("hamlet", cove_event,
                   "the Hamlet with the Cove embark-buff town event: its bonuses on every game"),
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
