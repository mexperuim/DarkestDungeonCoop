"""Set one key in one section of an ini, leaving the rest of the file alone.

    python tools\\ini_set.py <file> <section> <key>=<value> [<key>=<value> ...]

The mod reads the same key name from more than one section ([coop] host_profile
is the role bootstrap's, [net] host_profile is everyone else's), so a blind
search-and-replace sets the wrong one.
"""
import io
import sys


def set_key(lines, section, key, value):
    want = "[%s]" % section
    start = -1
    for i, line in enumerate(lines):
        if line.strip().lower() == want.lower():
            start = i
            break
    if start < 0:                       # no such section: add it at the end
        if lines and lines[-1].strip():
            lines.append("")
        lines.append(want)
        lines.append("%s=%s" % (key, value))
        return
    for i in range(start + 1, len(lines) + 1):
        if i == len(lines) or lines[i].startswith("["):
            lines.insert(i, "%s=%s" % (key, value))
            return
        head = lines[i].split("=", 1)[0].strip().lower()
        if head == key.lower():
            lines[i] = "%s=%s" % (key, value)
            return


path, section = sys.argv[1], sys.argv[2]
raw = io.open(path, encoding="utf-8-sig").read()
lines = raw.split("\n")
lines = [l.rstrip("\r") for l in lines]
for pair in sys.argv[3:]:
    k, v = pair.split("=", 1)
    set_key(lines, section, k, v)
io.open(path, "w", encoding="utf-8", newline="\r\n").write("\n".join(lines))
print("%s [%s] %s" % (path.rsplit("\\", 1)[-1], section, " ".join(sys.argv[3:])))
