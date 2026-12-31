"""Rules the source has to keep. Build.ps1 runs this first and stops on a failure.

    python tools\\check_source.py                 check
    python tools\\check_source.py --protocol-ok   after a changed network message: record it
                                                  (raise kProtocolVersion in net.h first)

1. GAME ADDRESSES AND POSITIONS LIVE IN dd_offsets.h ONLY. An update moves them; one file is
   what makes them findable and portable (tools/update_game.py).
2. A NETWORK MESSAGE THAT CHANGES NEEDS A NEW kProtocolVersion, or two versions of the mod
   connect and misread each other. The shape of every message struct and the MsgType numbers in
   net.h are fingerprinted in tools/protocol.txt together with the version they belong to.
3. EVERY SOURCE FILE IS IN docs/WHERE-TO-LOOK.md, so the table stays true.
"""
import glob
import hashlib
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, "DDCoop", "src")
STAMP = os.path.join(ROOT, "tools", "protocol.txt")

# Hex that is not a position inside the game: Windows' own structures and stack scanning.
NOT_GAME = {("crashinfo.cpp", "p + 0x200"), ("crashinfo.cpp", "Rsp + 0x800")}


def strip(text):
    """Comments and strings blanked, line numbers kept."""
    text = re.sub(r'"(?:[^"\\\n]|\\.)*"', '""', text)
    text = re.sub(r"/\*.*?\*/", lambda m: "\n" * m[0].count("\n"), text, flags=re.S)
    return re.sub(r"//[^\n]*", "", text)


def addresses():
    bad = []
    for path in sorted(glob.glob(os.path.join(SRC, "*.cpp")) + glob.glob(os.path.join(SRC, "*.h"))):
        name = os.path.basename(path)
        if name == "dd_offsets.h":
            continue
        for n, line in enumerate(strip(open(path, encoding="utf-8", errors="replace").read()).split("\n"), 1):
            hit = re.search(r"constexpr\s+(?:ptrdiff_t|uintptr_t)\s+k\w+\s*=\s*0x", line)
            if not hit:
                hit = next((m for m in re.finditer(r"\b[\w\])]+\s*\+\s*0x[0-9A-Fa-f]{2,}\b|At<[^>]+>\([^,()]+,\s*0x[0-9A-Fa-f]+", line)
                            if (name, m[0]) not in NOT_GAME), None)
            if hit:
                bad.append("%s:%d  %s" % (name, n, line.strip()[:100]))
    return bad


def unlisted():
    """Source files docs/WHERE-TO-LOOK.md does not mention."""
    table = open(os.path.join(ROOT, "docs", "WHERE-TO-LOOK.md"), encoding="utf-8").read()
    files = {os.path.splitext(os.path.basename(p))[0] for p in glob.glob(os.path.join(SRC, "*.cpp")) + glob.glob(os.path.join(SRC, "*.h"))}
    return sorted(f for f in files if "`%s`" % f not in table)


def protocol():
    text = strip(open(os.path.join(SRC, "net.h"), encoding="utf-8", errors="replace").read())
    version = re.search(r"kProtocolVersion\s*=\s*(\d+)", text)[1]
    parts = re.findall(r"enum class MsgType[^{]*\{.*?\};", text, re.S)
    parts += re.findall(r"struct \w*(?:Msg|Header)\s*\{.*?\n\};", text, re.S)
    shape = re.sub(r"\s+", " ", " ".join(parts))
    return version, hashlib.sha256(shape.encode()).hexdigest()[:16], len(parts)


def main(argv):
    version, shape, n = protocol()
    if "--protocol-ok" in argv:
        open(STAMP, "w", encoding="utf-8").write("%s %s\n" % (version, shape))
        print("recorded: protocol %s, %d messages" % (version, n))
        return 0
    failed = False
    bad = addresses()
    if bad:
        failed = True
        print("SOURCE CHECK: a game address or field position outside dd_offsets.h. Give it a name there:")
        print("\n".join("  " + b for b in bad[:20]))
    missing = unlisted()
    if missing:
        failed = True
        print("SOURCE CHECK: not in docs/WHERE-TO-LOOK.md: %s. Add each to the row of its main job." % ", ".join(missing))
    old = open(STAMP, encoding="utf-8").read().split() if os.path.exists(STAMP) else ["", ""]
    if [version, shape] != old:
        failed = True
        if version == old[0]:
            print("SOURCE CHECK: a network message in net.h changed, but kProtocolVersion is still %s. Raise it, then\n"
                  "  python tools\\check_source.py --protocol-ok" % version)
        else:
            print("SOURCE CHECK: kProtocolVersion went from %s to %s. If that is meant:\n"
                  "  python tools\\check_source.py --protocol-ok" % (old[0] or "nothing", version))
    if not failed:
        print("source check: addresses in one file, protocol %s unchanged" % version)
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
