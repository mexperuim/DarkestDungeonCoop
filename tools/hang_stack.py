"""Where is a FROZEN (not crashed) game's main thread?  No debugger needed.

    python tools\\hang_stack.py <install name or pid> [depth]

Suspends the process's oldest thread (the main thread), reads RIP and its stack, and
prints every stack value that points into Darkest.exe or the mod (dbghelp.dll) as
module+rva -- the probable call chain, innermost first. Resumes the thread after.
Then: map Darkest.exe rvas with tools\\disasm.py; mod rvas with the build's .map/.pdb.
"""
import ctypes
import ctypes.wintypes as wt
import os
import struct
import subprocess
import sys

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
psapi = ctypes.WinDLL("psapi", use_last_error=True)
TH32CS_SNAPTHREAD = 0x4


class THREADENTRY32(ctypes.Structure):
    _fields_ = [("dwSize", wt.DWORD), ("cntUsage", wt.DWORD), ("th32ThreadID", wt.DWORD),
                ("th32OwnerProcessID", wt.DWORD), ("tpBasePri", wt.LONG), ("tpDeltaPri", wt.LONG),
                ("dwFlags", wt.DWORD)]


class MODULEINFO(ctypes.Structure):
    _fields_ = [("lpBaseOfDll", ctypes.c_void_p), ("SizeOfImage", wt.DWORD), ("EntryPoint", ctypes.c_void_p)]


def pid_of(arg):
    if arg.isdigit():
        return int(arg)
    out = subprocess.run(["wmic", "process", "where", "name='Darkest.exe'", "get",
                          "ProcessId,ExecutablePath", "/format:csv"], capture_output=True, text=True).stdout
    for line in out.splitlines():
        parts = line.strip().split(",")
        if len(parts) >= 3 and ("\\%s\\" % arg.lower()) in parts[1].lower():
            return int(parts[2])
    raise SystemExit("no Darkest.exe running from %s" % arg)


def modules(hp):
    arr = (ctypes.c_void_p * 1024)()
    need = wt.DWORD()
    psapi.EnumProcessModulesEx(hp, arr, ctypes.sizeof(arr), ctypes.byref(need), 3)
    mods = []
    for i in range(need.value // 8):
        name = ctypes.create_unicode_buffer(260)
        psapi.GetModuleBaseNameW(hp, ctypes.c_void_p(arr[i]), name, 260)
        mi = MODULEINFO()
        psapi.GetModuleInformation(hp, ctypes.c_void_p(arr[i]), ctypes.byref(mi), ctypes.sizeof(mi))
        mods.append((name.value, mi.lpBaseOfDll or 0, mi.SizeOfImage))
    return mods


def where(mods, a):
    for n, b, s in mods:
        if b <= a < b + s:
            return "%s+0x%X" % (n, a - b)
    return None


def main(argv):
    pid = pid_of(argv[1])
    depth = int(argv[2]) if len(argv) > 2 else 40
    hp = k32.OpenProcess(0x1F0FFF, False, pid)
    snap = k32.CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0)
    te = THREADENTRY32()
    te.dwSize = ctypes.sizeof(te)
    best = None
    ok = k32.Thread32First(snap, ctypes.byref(te))
    while ok:
        if te.th32OwnerProcessID == pid:
            ht = k32.OpenThread(0x1FFFFF, False, te.th32ThreadID)
            c, e, kk, u = (wt.FILETIME() for _ in range(4))
            k32.GetThreadTimes(ht, ctypes.byref(c), ctypes.byref(e), ctypes.byref(kk), ctypes.byref(u))
            created = (c.dwHighDateTime << 32) | c.dwLowDateTime
            if best is None or created < best[0]:
                best = (created, te.th32ThreadID)
            k32.CloseHandle(ht)
        ok = k32.Thread32Next(snap, ctypes.byref(te))
    tid = best[1]
    ht = k32.OpenThread(0x1FFFFF, False, tid)
    mods = modules(hp)
    for sample in range(3):
        k32.SuspendThread(ht)
        raw = ctypes.create_string_buffer(1232 + 16)
        ctx = (ctypes.addressof(raw) + 15) & ~15
        struct.pack_into("<I", (ctypes.c_char * 1232).from_address(ctx), 0x30, 0x100003)  # CONTROL|INTEGER
        if not k32.GetThreadContext(ht, ctypes.c_void_p(ctx)):
            print("GetThreadContext failed", ctypes.get_last_error())
            k32.ResumeThread(ht)
            return 1
        buf = (ctypes.c_char * 1232).from_address(ctx)
        rsp = struct.unpack_from("<Q", buf, 0x98)[0]
        rip = struct.unpack_from("<Q", buf, 0xF8)[0]
        stack = ctypes.create_string_buffer(0x4000)
        got = ctypes.c_size_t()
        k32.ReadProcessMemory(hp, ctypes.c_void_p(rsp), stack, 0x4000, ctypes.byref(got))
        k32.ResumeThread(ht)
        print("sample %d  main thread %d  RIP %s" % (sample, tid, where(mods, rip) or hex(rip)))
        n = 0
        for off in range(0, got.value - 7, 8):
            v = struct.unpack_from("<Q", stack.raw, off)[0]
            w = where(mods, v)
            if w and (w.lower().startswith("darkest.exe") or w.lower().startswith("dbghelp.dll")):
                print("   rsp+%04X  %s" % (off, w))
                n += 1
                if n >= depth:
                    break
        if sample < 2:
            import time
            time.sleep(0.3)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
