r"""Print a dungeon's room graph and contents from a save folder's persist.map.json.

    python tools\cove_map.py [save folder]     default testsaves\seed
"""
import os
import struct
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dsave  # noqa: E402


def find(f, name):
    if f["name"] == name:
        return f
    for c in f["children"]:
        x = find(c, name)
        if x:
            return x
    return None


def load_map(folder):
    r = dsave.load(os.path.join(folder, "persist.map.json"))
    ss = find(r, "static_save")
    raw = ss["raw"][(-ss["vstart"]) % 4:]
    n = struct.unpack_from("<i", raw)[0]
    p = os.path.join(tempfile.gettempdir(), "ddcoop_static_map.bin")
    open(p, "wb").write(raw[4:4 + n])
    static = find(dsave.load(p), "areas")
    dyn = find(find(r, "static_dynamic"), "areas")
    areas = {}
    for a in static["children"]:
        doors = []
        for c in a["children"]:
            if c["name"].startswith("door"):
                to = dsave.value(dsave.child(c, "area_to"))
                if to != "none":
                    doors.append((int(c["name"][4:]), to))
        areas[a["name"]] = {"doors": doors, "tiles": []}
    for a in dyn["children"]:
        for t in dsave.child(a, "tiles")["children"]:
            v = {c["name"]: dsave.value(c) for c in t["children"]}
            areas[a["name"]]["tiles"].append(v)
    return areas, dsave.value(find(r, "entrance_id"))


if __name__ == "__main__":
    folder = sys.argv[1] if len(sys.argv) > 1 else os.path.join(
        os.path.dirname(os.path.abspath(__file__)), "..", "testsaves", "seed")
    areas, entrance = load_map(folder)
    print("entrance", entrance)
    for name in sorted(areas):
        a = areas[name]
        tiles = " ".join("%d:c%s/m%s/%s" % (i, t["content"], t["mash_type"], t["mash_index"])
                         for i, t in enumerate(a["tiles"]) if t["content"] or t["mash_index"] != -1)
        print("%s  doors %s  %s" % (name, " ".join("%d->%s" % d for d in a["doors"]), tiles))
