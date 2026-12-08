"""Three games for a MANUAL test: host + two guests, connected by themselves, nothing automated.

    python tools\\manual3.py            fresh Cove seed in co-op slot 5, the host loads it itself
    python tools\\manual3.py --menu     the host stops at the main menu; pick the campaign there

Off in all three: scripted input, screenshots, the hero AI, the engine playing a guest's
monsters, panel autoplay, the log console windows. On: sticky roles, so each game comes up as
host / guest and the guests connect and follow by themselves. The master campaign (slot 1) is
left alone and writable. Stop everything with `python tools\\coop.py kill`.
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import coop  # noqa: E402

MANUAL = {"screenshot": 0, "remote_input": 0, "hero_ai": 0, "auto_heroes": 0,
          "auto_monsters": 0, "panel_autoplay": 0, "console": 0}


def main(argv):
    menu = "--menu" in argv
    coop.kill_all()
    coop.protect_master(False)
    if not menu and os.path.isdir(coop.SEED_DIR):
        n = coop.copy_save_set(coop.SEED_DIR, coop.profile_dir(coop.HOST_SLOT))
        print("fresh Cove seed -> co-op slot %d (%d files)" % (coop.HOST_SLOT, n))
    coop.ini_set(coop.install_for("host"), "coop", teams="HHH")

    host_flags = dict(MANUAL)
    if menu:
        host_flags["host_autoload"] = 0
    coop.launch("host", coop.HOST_SLOT, flags_override=host_flags)
    if not coop.wait_for("host", "input gate ON", timeout=180):
        print("host: never finished starting up")
        return 1
    for role, slot in (("guest", coop.GUEST_SLOT), ("guest2", coop.GUEST2_SLOT)):
        coop.launch(role, slot, flags_override=MANUAL)
        if not coop.wait_for(role, "net: the host accepted the password", timeout=240):
            print("%s: never connected" % role)
            return 1
        print("%s: connected" % role)
    print("three games are up; nothing is automated -- press SPACE on each loading screen")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
