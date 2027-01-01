"""Windows for a HAND test of the release build: no role, no developer flags.

    python tools\\hand_test.py [N]        N windows (default 4), one per install

Each process is only told that it may run beside another copy of the game
(DD_COOP_SECOND_INSTANCE=1). Roles are chosen in the panel (F9 -> Connection ->
Host / Join), exactly as a player does. Every game that joins keeps its saves in
its own folder (DDCoop\\joined\\<k>), so the windows cannot collide whichever
campaign is hosted.

The Cove test campaign in co-op slot 5 is put back to its start first.
Install the release ini before using this.
"""
import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import coop  # noqa: E402
import rig  # noqa: E402  (where the game installs are)

ROOT = rig.COMMON
_SEATS = coop.by_role()   # host, guest, guest2, guest3 -- from the installs' own ddcoop.ini
INSTALLS = [os.path.basename(_SEATS[r]) for r in ("host", "guest", "guest2", "guest3") if r in _SEATS]


def main(argv):
    n = int(argv[1]) if len(argv) > 1 else 4
    if coop.running():
        return "games are already running (python tools\\coop.py kill)"
    files = coop.copy_save_set(coop.SEED_DIR, coop.profile_dir(coop.HOST_SLOT))
    print("Cove test campaign -> co-op slot %d (%d files)" % (coop.HOST_SLOT, files))
    for i, install in enumerate(INSTALLS[:n]):
        w64 = os.path.join(ROOT, install, "_windows", "win64")
        with open(os.path.join(w64, "dbghelp.dll"), "rb") as f:
            if b"STEAM SAVES GUARD" not in f.read():      # coop.launch: the player's own Steam saves
                return "%s: this build has no guard for the player's own Steam saves -- not started" % install
        coop.check_cloud("before %s starts" % install)
        env = dict(os.environ)
        for k in ("DD_COOP_ROLE", "DD_COOP_HOST_PROFILE", "DD_COOP_GUEST_PROFILE",
                  "DD_COOP_JOINED", "DD_COOP_RESTARTED_FOR"):
            env.pop(k, None)
        env["DD_COOP_SECOND_INSTANCE"] = "1"
        argv2 = [os.path.join(w64, "Darkest.exe"), "-size", "1280", "720", "-skipfeflowintro",
                 "-skiptutorial"] + (["-nomusic"] if i else [])
        p = subprocess.Popen(argv2, cwd=os.path.join(ROOT, install), env=env)
        print("%s: pid %d" % (install, p.pid))
        time.sleep(4)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
