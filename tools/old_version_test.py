"""A player with 1.6.0 and a player with this build cannot play together: both are told so, and nothing is sent.
1.6.0 itself is never started (it can list the player's own Steam campaigns): this script sends the first message
1.6.0 sends, byte for byte by its source (protocol 66, no game behind it).

    python tools\\old_version_test.py

1: a 1.6.0 guest dials this build's host. 2: this build's guest dials a 1.6.0 host.
What 1.6.0 itself shows is not tested here; its own check is the same code.
"""
import os
import socket
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import coop  # noqa: E402

PORT, OLD = 27600, 66
SESSION = ["-skiptutorial", "-skipfeflowintro", "-nomusic"]


def hello(role):
    """net.cpp of v1.6.0: a length, then AuthHelloMsg {"DDA1", protocol, role 1 host / 2 guest, pad[2], nonce[32]}"""
    body = struct.pack("<4sBB2x32s", b"DDA1", OLD, role, os.urandom(32))
    return struct.pack("<I", len(body)) + body


def until_closed(s, seconds=20):
    """Everything the other side sends until it hangs up; None when it never does."""
    s.settimeout(seconds)
    got = b""
    try:
        while True:
            b = s.recv(4096)
            if not b:
                return got
            got += b
    except ConnectionError:
        return got
    except socket.timeout:
        return None


def told(role, who):
    line = coop.wait_for(role, "VERSION MISMATCH", timeout=20)
    return line and ("The %s has another version of DD Co-op (protocol %d; yours is " % (who, OLD)) in line and line


def old_guest():
    coop.launch("host", coop.HOST_SLOT, extra=SESSION, flags_override={"host_autoload": 0})
    if not coop.wait_for("host", "init complete", timeout=180):
        return "the host never started"
    end, s = time.time() + 30, None
    while not s and time.time() < end:
        try:
            s = socket.create_connection(("127.0.0.1", PORT), timeout=5)
        except OSError:
            time.sleep(1)
    if not s:
        return "the host does not listen"
    with s:
        s.sendall(hello(2))
        got = until_closed(s)
    line = told("host", "guest")
    print("  the host sent %s byte(s) before it hung up\n  %s" % ("?" if got is None else len(got), line))
    if got is None:
        return "the host did not hang up"
    if len(got) > 200:
        return "the host sent more than its greeting"
    return "" if line else "the host was not told why"


def old_host():
    with socket.socket() as srv:
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)
        srv.bind(("127.0.0.1", PORT))
        srv.listen(4)
        srv.settimeout(240)
        coop.launch("guest", coop.GUEST_SLOT, extra=SESSION)
        s, _ = srv.accept()
        with s:
            s.sendall(hello(1))
            got = until_closed(s)
        line = told("guest", "host")
        print("  the guest sent %s byte(s) before it hung up\n  %s" % ("?" if got is None else len(got), line))
        srv.settimeout(20)
        try:
            srv.accept()[0].close()
            return "the guest dialled again: it cannot help, and the message would flicker"
        except socket.timeout:
            pass
    if got is None:
        return "the guest did not hang up"
    return "" if line else "the guest was not told why"


def main():
    if coop.running():
        return "games are already running"
    for name, case in (("a 1.6.0 guest, this build's host", old_guest), ("this build's guest, a 1.6.0 host", old_host)):
        print(name)
        try:
            why = case()
        finally:
            coop.kill_all()
        if why:
            return "%s: %s" % (name, why)
    print("PASS: refused both ways, with the reason")
    return 0


if __name__ == "__main__":
    sys.exit(main())
