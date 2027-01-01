"""A menu that lists the player's own Steam campaigns closes the game before anything in it can be opened
(storage_mode.cpp). The Steam names are planted in the game's memory; the real list is never made and Steam's own
files are only compared, never used.

    python tools\\steam_list_test.py

1: the whole mod is up. 2: nothing of the mod comes up but what starts with the game itself. 3: as in a release, with
the message on screen: the game stands still behind it, and closes when it is answered.
"""
import ctypes
import os
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import all_tests  # noqa: E402
import coop  # noqa: E402

CLOSED_BY_THE_GUARD = 77


def cycles(thread):
    """How much that thread has run since it began: the same number twice means it stood still."""
    k32 = ctypes.WinDLL("kernel32")
    k32.OpenThread.restype = ctypes.c_void_p
    h = ctypes.c_void_p(k32.OpenThread(0x0040, False, thread))
    n = ctypes.c_uint64(0)
    if h.value:
        k32.QueryThreadCycleTime(h, ctypes.byref(n))
        k32.CloseHandle(h)
    return n.value


def cycles_a_ms():
    """What a thread that runs all the time counts in a millisecond."""
    k32 = ctypes.WinDLL("kernel32")
    me, t = k32.GetCurrentThreadId(), time.thread_time()
    a = cycles(me)
    while time.thread_time() - t < 0.2:
        pass
    return int((cycles(me) - a) / ((time.thread_time() - t) * 1000))


def answer_message(pid, seen):
    """On the tests' hidden desktop: wait for the message of that game, see that the game stands still, press OK."""
    u = ctypes.WinDLL("user32")
    u.OpenDesktopW.restype = ctypes.c_void_p
    desk = ctypes.c_void_p(u.OpenDesktopW(coop.HIDDEN_DESKTOP, 0, False, 0x01FF))
    if not desk.value or not u.SetThreadDesktop(desk):
        seen.append("the test cannot see the hidden desktop")
        return
    found, game = [], []

    @ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)
    def look(hwnd, _):
        who, cls = ctypes.c_ulong(0), ctypes.create_unicode_buffer(64)
        thread = u.GetWindowThreadProcessId(ctypes.c_void_p(hwnd), ctypes.byref(who))
        u.GetClassNameW(ctypes.c_void_p(hwnd), cls, 64)
        if who.value == pid and cls.value == "#32770":
            found.append(hwnd)
        elif who.value == pid and u.IsWindowVisible(ctypes.c_void_p(hwnd)):
            game.append((thread, cls.value))
        return True
    end = time.time() + 170
    while not found and time.time() < end:
        time.sleep(0.5)
        u.EnumDesktopWindows(desk, look, None)
    if found:
        time.sleep(2)
        print("  windows of the game: %s" % sorted(set(game)))
        before = [cycles(t) for t in sorted({t for t, _ in game})]
        time.sleep(5)
        after = [cycles(t) for t in sorted({t for t, _ in game})]
        print("  cycles in 5 s: %s (the PC counts %d a ms)" % ([b - a for a, b in zip(before, after)], cycles_a_ms()))
        # Stopping it costs a little, and while the message does not answer it is let on for a moment. Measured
        # 2027-01-01 on a busy PC: 0.1 ms of these 5 s at most. Less than one frame is standing still.
        frame = 16 * cycles_a_ms()
        seen.append(bool(before) and 0 not in before and all(b - a < frame for a, b in zip(before, after)))
        u.GetDlgItem.restype = ctypes.c_void_p
        ok = u.GetDlgItem(ctypes.c_void_p(found[0]), 2)     # a message with nothing but OK gives it Cancel's number
        u.PostMessageW(ctypes.c_void_p(ok), 0x00F5, None, None)                           # BM_CLICK
        time.sleep(5)
        if u.IsWindow(ctypes.c_void_p(found[0])):
            print("  the message is still there 5 s after OK")


def one(mode):
    coop.copy_save_set(coop.SEED_DIR, coop.profile_dir(coop.HOST_SLOT))
    k32 = ctypes.WinDLL("kernel32")
    k32.OpenProcess.restype = ctypes.c_void_p
    code = ctypes.c_ulong(0)
    try:
        p = coop.launch("host", coop.HOST_SLOT, extra=["-skiptutorial", "-skipfeflowintro", "-nomusic"],
                        flags_override={"test_steam_list": mode})
        seen = []
        if mode == 3:
            threading.Thread(target=answer_message, args=(p.pid, seen), daemon=True).start()
        h = ctypes.c_void_p(k32.OpenProcess(0x101000, False, p.pid))     # wait, ask for the exit code
        if not h.value:
            return "no handle to the game"
        k32.WaitForSingleObject(h, 180000)
        k32.GetExitCodeProcess(h, ctypes.byref(code))
        k32.CloseHandle(h)
    finally:
        coop.kill_all()
        coop.ini_set(coop.install_for("host"), "diag", test_steam_list=0)
    time.sleep(1)
    text = ""
    path = coop.log_path(coop.install_for("host"))
    if os.path.exists(path):
        with open(path, encoding="utf-8", errors="replace") as f:
            text = f.read()
    if mode == 3:
        print("  the message came up and the game stood still behind it: %s" % seen)
    if code.value != CLOSED_BY_THE_GUARD:
        return "the guard did not close the game (exit code %d)" % code.value
    if "LOADING CAMPAIGN" in text:
        return "a campaign was loaded"
    if mode == 1 and not ("DEVELOPER TEST -- a slot in the menu" in text and "STEAM SAVES GUARD" in text):
        return "the log does not say why the game closed"
    if mode == 3 and seen != [True]:
        return "the message did not come up, or the game went on behind it: %s" % seen
    if mode == 2 and "init complete" in text:
        return "the rest of the mod came up: this proves nothing"
    return ""


def main():
    if coop.running():
        return "games are already running"
    saves = all_tests.own_saves()
    for mode in (1, 2, 3, 3, 3):
        why = one(mode)
        changed = all_tests.changed_saves(saves)
        if why or changed:
            return "case %d: %s %s" % (mode, why, "own saves changed: %s" % changed[:5] if changed else "")
        print("case %d: the game closed at its menu by itself, nothing was loaded" % mode)
    print("PASS: %d own save files unchanged" % len(saves))
    return 0


if __name__ == "__main__":
    sys.exit(main())
