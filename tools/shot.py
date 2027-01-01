"""Take a picture of a running game's own frame.

    python tools\\shot.py                 both games
    python tools\\shot.py host            just the host
    python tools\\shot.py guest --scale 2 half size

The mod reads the frame back inside its GL context (see DDCoop\\src\\
screenshot.cpp), which is the only way to photograph a window that is behind the
other one, minimised, or unfocused -- and during testing one of the two games
always is. It writes the pixels raw; this encodes the PNG, because a PNG writer
on a game's render thread is not worth the risk.

Needs [diag] screenshot=1 in that install's ddcoop.ini. Exits non-zero if a game
did not answer, which usually just means it is not running.
"""
import os
import struct
import sys
import time
import zlib
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rig  # noqa: E402  (where the game installs are)

INSTALLS = [
    os.path.join(rig.COMMON, r"DarkestDungeon"),
    os.path.join(rig.COMMON, r"DarkestDungeon2"),
]
# THE THIRD PLAYER (2026-10-04): a hardlink clone like DarkestDungeon2
# (tools\Link-P2Install.ps1 -Target ...DarkestDungeon3). Its ini says [coop] role=guest
# for the mod and harness_seat=guest2 for these tools, which name it "guest2".
# THE FOURTH (2026-10-09): DarkestDungeon4, harness_seat=guest3.
# PLAYERS 5-8 (2026-12-06): DarkestDungeon5..8, harness_seat=guest4..guest7.
for _extra in [os.path.join(rig.COMMON, "DarkestDungeon%d" % _n) for _n in range(3, 9)]:
    if os.path.isfile(os.path.join(_extra, "_windows", "win64", "Darkest.exe")):
        INSTALLS.append(_extra)

OUT_DIR = os.path.join(os.environ.get("TEMP", "."), "ddcoop-shots")


def win64(install):
    return os.path.join(install, "_windows", "win64")


def _ini_value(install, key):
    path = os.path.join(win64(install), "ddcoop.ini")
    section = ""
    try:
        with open(path, encoding="utf-8-sig") as f:
            for line in f:
                line = line.strip()
                if line.startswith("["):
                    section = line.strip("[]").lower()
                elif section == "coop" and "=" in line and                         line.split("=", 1)[0].strip().lower() == key:
                    return line.split("=", 1)[1].strip().lower()
    except OSError:
        pass
    return ""


def mod_role_of(install):
    """The role the MOD runs as: [coop] role (host / guest)."""
    return _ini_value(install, "role")


def role_of(install):
    """The harness's name for that install: [coop] harness_seat if set (the third
    player, "guest2"), else [coop] role, or '' if it says nothing."""
    seat = _ini_value(install, "harness_seat")
    if seat:
        return seat
    path = os.path.join(win64(install), "ddcoop.ini")
    section = ""
    try:
        with open(path, encoding="utf-8-sig") as f:
            for line in f:
                line = line.strip()
                if line.startswith("["):
                    section = line.strip("[]").lower()
                elif section == "coop" and line.lower().startswith("role"):
                    return line.split("=", 1)[1].strip().lower()
    except OSError:
        pass
    return ""


_seats = {}


def installs_by_role():
    """A seat stays the same for a whole run; a file a game is just rewriting reads as empty for a moment."""
    _seats.update({role_of(i): i for i in INSTALLS if i not in _seats.values() and role_of(i)})
    return dict(_seats)


def write_png(path, rgba, w, h, scale=1):
    """RGBA top-down -> PNG. Alpha is dropped: it is 255 everywhere in a frame
    read back from the back buffer, and carrying it costs a third of the file."""
    if scale > 1:
        # Point sampling. Averaging looks nicer and hides exactly the kind of
        # single-pixel edge this is used to inspect.
        sw, sh = w // scale, h // scale
        out = bytearray()
        for y in range(sh):
            src = (y * scale) * w * 4
            out.append(0)
            row = rgba[src:src + w * 4]
            for x in range(sw):
                o = x * scale * 4
                out += row[o:o + 3]
        w, h = sw, sh
    else:
        out = bytearray()
        for y in range(h):
            src = y * w * 4
            out.append(0)                       # filter type 0 (none)
            row = rgba[src:src + w * 4]
            out += bytes(b for i, b in enumerate(row) if i % 4 != 3)

    def chunk(tag, data):
        return (struct.pack(">I", len(data)) + tag + data +
                struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(out), 6))
    png += chunk(b"IEND", b"")
    with open(path, "wb") as f:
        f.write(png)
    return w, h


def capture(install, label, timeout=15.0, scale=1):
    d = win64(install)
    req = os.path.join(d, "ddcoop-shot.req")
    raw = os.path.join(d, "ddcoop-shot.raw")
    ready = os.path.join(d, "ddcoop-shot.ready")
    for stale in (raw, ready):
        try:
            os.remove(stale)
        except OSError:
            pass
    with open(req, "w") as f:
        f.write(label)

    deadline = time.time() + timeout
    while time.time() < deadline:
        if os.path.exists(ready):
            break
        time.sleep(0.1)
    else:
        try:
            os.remove(req)
        except OSError:
            pass
        return None

    with open(raw, "rb") as f:
        blob = f.read()
    if len(blob) < 16 or blob[:8] != b"DDSHOT01":
        return None
    w, h = struct.unpack("<II", blob[8:16])
    pixels = blob[16:]
    if len(pixels) < w * h * 4:
        return None

    os.makedirs(OUT_DIR, exist_ok=True)
    stamp = time.strftime("%H%M%S")
    out = os.path.join(OUT_DIR, "%s-%s.png" % (label, stamp))
    ow, oh = write_png(out, pixels, w, h, scale)
    for f_ in (raw, ready):
        try:
            os.remove(f_)
        except OSError:
            pass
    return out, ow, oh


def main(argv):
    scale = 1
    if "--scale" in argv:
        i = argv.index("--scale")
        scale = int(argv[i + 1])
        del argv[i:i + 2]

    want = [a.lower() for a in argv[1:]] or ["both"]
    if "both" in want or "all" in want:
        want = ["host", "guest"]

    by_role = installs_by_role()
    failed = 0
    for role in want:
        install = by_role.get(role)
        if not install:
            print("%s: no install is set to that role" % role)
            failed += 1
            continue
        got = capture(install, role, scale=scale)
        if not got:
            print("%s: no answer -- is it running with [diag] screenshot=1?" % role)
            failed += 1
            continue
        print("%s: %s  (%dx%d)" % (role, got[0], got[1], got[2]))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
