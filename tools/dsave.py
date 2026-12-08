"""Decode a Darkest Dungeon binary save (*.json beginning 01 B1 00 00) into a tree of
(name, raw value bytes). Types are not stored; value() guesses (int, 4cc, string).

    python tools\\dsave.py <file> [--grep NAME]     print the tree
"""
import struct
import sys


def load(path):
    d = open(path, "rb").read()
    if d[:4] != b"\x01\xb1\x00\x00":
        raise ValueError("not a binary save: %s" % path)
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


def dump(f, depth=0, out=sys.stdout):
    v = value(f)
    out.write("%s%s%s\n" % ("  " * depth, f["name"], "" if v is None else " = %r" % (v,)))
    for c in f["children"]:
        dump(c, depth + 1, out)


if __name__ == "__main__":
    dump(load(sys.argv[1]))
