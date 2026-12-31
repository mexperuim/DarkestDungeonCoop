"""Copies of the test save points without any mods in their list, for pictures of the plain game.

    python tools\\clean_saves.py            savepoints\\<name> -> savepoints\\clean_<name>, all of them

Only the list's entries go; the values stay where they are in the file, nothing else moves.
"""
import os
import shutil
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import dsave  # noqa: E402

POINTS = os.path.join(os.environ["USERPROFILE"], "Documents", "Darkest", "DDCoop", "savepoints")
NAMES = ("beginning_dungeon", "farmstead", "necromancer", "hound", "before_campfire", "hamlet")


def without_children(data, name):
    """The save with every object called name emptied."""
    (n1, off1) = struct.unpack_from("<II", data, 0x14)
    (n2, off2) = struct.unpack_from("<II", data, 0x2C)
    (size, off) = struct.unpack_from("<II", data, 0x38)
    objects = [list(struct.unpack_from("<iiii", data, off1 + 16 * i)) for i in range(n1)]
    fields = [list(struct.unpack_from("<iiI", data, off2 + 12 * i)) for i in range(n2)]
    body = data[off:off + size]

    def label(f):
        return body[f[1]:f[1] + ((f[2] >> 2) & 0x1FF) - 1].decode("latin-1")

    gone = set()
    for f_i, f in enumerate(fields):
        if f[2] & 1 and label(f) == name and f_i not in gone:
            o = objects[(f[2] >> 11) & 0xFFFFF]
            gone.update(range(f_i + 1, f_i + 1 + o[3]))
            up, all_below = o[0], o[3]
            o[2] = o[3] = 0
            while up >= 0:
                objects[up][3] -= all_below
                up = objects[up][0]
    new_field = {}
    for i in range(n2):
        if i not in gone:
            new_field[i] = len(new_field)
    new_object = {-1: -1}
    for i, o in enumerate(objects):
        if o[1] in new_field:
            new_object[i] = len(new_object) - 1
    kept_objects = [(new_object[o[0]], new_field[o[1]], o[2], o[3]) for o in objects if o[1] in new_field]
    kept_fields = []
    for i, (h, at, info) in enumerate(fields):
        if i in gone:
            continue
        if info & 1:
            info = (info & ~(0xFFFFF << 11)) | (new_object[(info >> 11) & 0xFFFFF] << 11)
        kept_fields.append((h, at, info))
    head = bytearray(data[:off1])
    m1 = b"".join(struct.pack("<iiii", *o) for o in kept_objects)
    m2 = b"".join(struct.pack("<iiI", *f) for f in kept_fields)
    struct.pack_into("<III", head, 0x10, len(m1), len(kept_objects), off1)
    struct.pack_into("<II", head, 0x2C, len(kept_fields), off1 + len(m1))
    struct.pack_into("<II", head, 0x38, size, off1 + len(m1) + len(m2))
    return bytes(head) + m1 + m2 + body + data[off + size:]


def main():
    for name in NAMES:
        src, dst = os.path.join(POINTS, name), os.path.join(POINTS, "clean_" + name)
        if not os.path.isdir(src):
            continue
        shutil.rmtree(dst, ignore_errors=True)
        shutil.copytree(src, dst)
        path = os.path.join(dst, "persist.game.json")
        with open(path, "rb") as f:
            old = f.read()
        new = without_children(old, "applied_ugcs_1_0")
        with open(path, "wb") as f:
            f.write(new)
        tree = dsave.parse(new, 0, path)
        left = [len(h["children"]) for h in dsave.find(tree, "applied_ugcs_1_0")]
        print("clean_%s: %d -> %d bytes, mods listed %s" % (name, len(old), len(new), left))


if __name__ == "__main__":
    main()
