#!/usr/bin/env python3
"""dump_strings.py -- regenerate the raw research corpus from Darkest.exe.

Run this first after a game update; rtti_map.py and leak_names.py read what it
writes. No dependencies.

    research/strings_ascii.txt   sorted unique printable ASCII runs (>= 6 chars)
    research/strings_utf16.txt   same for UTF-16LE
    research/rtti_raw.txt        raw ".?AV..." / ".?AU..." type descriptor names
"""
import os
import re
import sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rig  # noqa: E402  (where the game installs are)

HERE = os.path.dirname(os.path.abspath(__file__))
RESEARCH = os.path.join(HERE, "..", "research")
DEFAULT_EXE = rig.EXE


def main():
    exe = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_EXE
    data = open(exe, "rb").read()
    os.makedirs(RESEARCH, exist_ok=True)
    print("[*] %s (%.1f MB)" % (exe, len(data) / 1e6))

    def write(name, lines):
        path = os.path.join(RESEARCH, name)
        with open(path, "w", encoding="utf-8") as f:
            f.write("\n".join(lines))
        print("[+] %s (%d entries)" % (name, len(lines)))

    ascii_runs = sorted(set(m.decode("ascii") for m in re.findall(rb"[ -~]{6,}", data)))
    write("strings_ascii.txt", ascii_runs)

    wide = sorted(set(m.decode("utf-16-le") for m in re.findall(rb"(?:[ -~]\x00){6,}", data)))
    write("strings_utf16.txt", wide)

    # Keep the character class wide enough for template and lambda names --
    # dropping '<' and '>' truncates exactly the lambda types that leak
    # enclosing function names.
    rtti = sorted(set(m.decode("ascii", "replace")
                      for m in re.findall(rb"\.\?A[VU][A-Za-z0-9_@?$<>\-]{2,220}", data)))
    write("rtti_raw.txt", rtti)


if __name__ == "__main__":
    main()
