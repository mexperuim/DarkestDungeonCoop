"""Decode a Darkest Dungeon binary save (*.json beginning 01 B1 00 00) into a tree of
(name, raw value bytes). Types are not stored; value() guesses (int, 4cc, string).

    python tools\\dsave.py <file> [--grep NAME]     print the tree
"""
import struct
import sys


MAGIC = b"\x01\xb1\x00\x00"


def load(path):
    return parse(open(path, "rb").read(), 0, path)


def parse(d, base=0, what="save"):
    """The tree of a binary save held in bytes d. Every field's "abs" is where its value starts in
    the OUTERMOST file (base = where d starts in it), so a value can be written back in place."""
    if d[:4] != MAGIC:
        raise ValueError("not a binary save: %s" % what)
    (meta1_size, n1, meta1_off) = struct.unpack_from("<III", d, 0x10)
    (n2, meta2_off) = struct.unpack_from("<II", d, 0x2C)
    (data_len, data_off) = struct.unpack_from("<II", d, 0x38)
    data = d[data_off:data_off + data_len]
    meta1 = [struct.unpack_from("<iiii", d, meta1_off + 16 * i) for i in range(n1)]
    fields = []
    for i in range(n2):
        h, off, info = struct.unpack_from("<iiI", d, meta2_off + 12 * i)
        fields.append({"off": off, "obj": info & 1, "nlen": (info >> 2) & 0x1FF,
                       "m1": (info >> 11) & 0xFFFFF})
    for i, f in enumerate(fields):
        f["name"] = data[f["off"]:f["off"] + f["nlen"] - 1].decode("latin-1")
        start = f["off"] + f["nlen"]
        end = fields[i + 1]["off"] if i + 1 < len(fields) else len(data)
        f["raw"] = data[start:end]
        f["vstart"] = start
        f["abs"] = base + data_off + start
        f["children"] = []
    # Object i's children follow it; meta1 says how many direct children it has.
    root = {"name": "<root>", "children": [], "obj": 1, "raw": b""}
    stack = [(root, 1 << 30)]
    for f in fields:
        while stack[-1][1] == 0:
            stack.pop()
        parent, left = stack[-1]
        parent["children"].append(f)
        stack[-1] = (parent, left - 1)
        if f["obj"]:
            stack.append((f, meta1[f["m1"]][2]))
    return root["children"][0] if len(root["children"]) == 1 else root


def value(f):
    raw = f["raw"]
    if f["obj"]:
        return None
    if len(raw) == 1:
        return raw[0]
    # Values of 4+ bytes are aligned to 4 within the data block.
    pad = (-f["vstart"]) % 4
    r = raw[pad:] if len(raw) > pad else raw
    if len(r) >= 8:
        n = struct.unpack_from("<i", r)[0]
        if 0 < n <= len(r) - 4 and r[4 + n - 1] == 0:
            return r[4:4 + n - 1].decode("latin-1")
    if len(r) == 4:
        n = struct.unpack_from("<i", r)[0]
        if all(32 <= b < 127 for b in r):
            return r.decode("latin-1")
        return n
    return r.hex()


def child(f, name):
    for c in f["children"]:
        if c["name"] == name:
            return c
    return None


def nested(f):
    """A value that is itself a binary save (a hero's hero_file_data/raw_data): its tree, offsets
    still in the outer file. None if it is not one."""
    raw = f.get("raw", b"")
    pad = (-f["vstart"]) % 4
    if f["obj"] or len(raw) < pad + 8:
        return None
    n = struct.unpack_from("<i", raw, pad)[0]
    blob = raw[pad + 4:pad + 4 + n]
    if n <= 0 or blob[:4] != MAGIC:
        return None
    return parse(blob, f["abs"] + pad + 4, f["name"])


def find(f, name, out=None):
    """Every field called name under f, nested saves included, in file order."""
    out = [] if out is None else out
    for c in f["children"]:
        if c["name"] == name:
            out.append(c)
        find(c, name, out)
        inner = nested(c)
        if inner:
            if inner["name"] == name:
                out.append(inner)
            find(inner, name, out)
    return out


def number_at(f):
    """(absolute offset, the 4 raw bytes) of a 4-byte value: ints and floats are both 4 bytes,
    aligned to 4 within the data block."""
    pad = (-f["vstart"]) % 4
    if f["obj"] or len(f["raw"]) < pad + 4:
        raise ValueError("%s holds no 4-byte value" % f["name"])
    return f["abs"] + pad, f["raw"][pad:pad + 4]


def write_number(buf, f, value, kind):
    """Write a 4-byte int ("i") or float ("f") over field f, in place, in the file's bytes buf
    (a bytearray). Same size, so nothing else in the file moves."""
    at, _ = number_at(f)
    struct.pack_into("<" + kind, buf, at, value)


def dump(f, depth=0, out=sys.stdout):
    v = value(f)
    out.write("%s%s%s\n" % ("  " * depth, f["name"], "" if v is None else " = %r" % (v,)))
    for c in f["children"]:
        dump(c, depth + 1, out)


if __name__ == "__main__":
    dump(load(sys.argv[1]))
