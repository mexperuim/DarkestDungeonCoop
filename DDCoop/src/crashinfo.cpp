// crashinfo.cpp -- turn "the game died" into "the game died at rva X".
//
// The flip experiment kills the process with no clean shutdown and no minidump,
// which is not enough to act on. A vectored exception handler catches the fault
// first and writes the exception code, the faulting instruction as a module RVA
// (so it can be pasted straight into Ghidra), and the address being
// dereferenced. If the theory is right -- that setting the multiplayer flag
// sends the game down networked code paths whose session objects do not exist --
// this should show an access violation reading somewhere near null.
//
// It only reports; it never swallows anything. VEH_CONTINUE_SEARCH lets the
// game's own handler run exactly as it would have.

#include "crashinfo.h"

#include <windows.h>
#include <dbghelp.h>
#include <cstdio>
#include <cstring>

#include "log.h"

namespace ddc {
namespace {

uintptr_t g_base = 0;
uintptr_t g_text_begin = 0;
uintptr_t g_text_end = 0;
long g_reported = 0;

// THE CRASH CATCHER (2026-10-24). The reporter below logs a fault, and Windows
// keeps a dump of a crash it sees -- but a guest died at the end of a fight with
// neither: no "!!! EXCEPTION" line, no Windows crash record, no dump, its socket
// closed a tenth of a second after its last log line. A game dies that quietly
// when its stack is used up (the fault cannot even be handed to a handler) or
// when it is killed. So: room on the game thread's stack for the handler, a dump
// written by a thread of our own (a thread with no stack left cannot write one),
// and a small file the game thread's current step is written into -- a mapped
// file, which Windows keeps even when the process is killed outright.
using DumpFn = BOOL(WINAPI*)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE,
                             PMINIDUMP_EXCEPTION_INFORMATION,
                             PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
DumpFn g_dump = nullptr;
HANDLE g_dump_go = nullptr;      // the writer thread waits on this
HANDLE g_dump_done = nullptr;
EXCEPTION_POINTERS* g_dump_info = nullptr;
DWORD g_dump_thread = 0;
volatile long g_dumped = 0;
char g_dump_path[MAX_PATH] = {};
char g_dir[MAX_PATH] = {};       // _windows\win64, beside the log
LPTOP_LEVEL_EXCEPTION_FILTER g_prev_filter = nullptr;

// The last-run file: one text line, rewritten in place.
//   "<pid> <started> <clean|RUNNING> <step> <when>"
constexpr int kRunFileSize = 256;
char* g_run = nullptr;
char g_started[32] = {};
const char* g_step = "starting";
int g_test_crash = 0;

// test_crash=2: recursion with a frame the optimiser cannot fold away.
__declspec(noinline) int Recurse(volatile int depth) {
    volatile char pad[4096];
    pad[0] = static_cast<char>(depth);
    return Recurse(depth + 1) + pad[0];
}

DWORD WINAPI DumpWriter(void*) {
    WaitForSingleObject(g_dump_go, INFINITE);
    HANDLE f = CreateFileA(g_dump_path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION ei{};
        ei.ThreadId = g_dump_thread;
        ei.ExceptionPointers = g_dump_info;
        ei.ClientPointers = FALSE;
        const auto type = static_cast<MINIDUMP_TYPE>(
            MiniDumpWithIndirectlyReferencedMemory | MiniDumpWithDataSegs |
            MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules);
        g_dump(GetCurrentProcess(), GetCurrentProcessId(), f, type,
               g_dump_info ? &ei : nullptr, nullptr, nullptr);
        CloseHandle(f);
    }
    SetEvent(g_dump_done);
    return 0;
}

// Once per crash. The faulting thread only signals and waits: it may have no
// stack left to do more.
void WriteDump(EXCEPTION_POINTERS* info) {
    if (!g_dump || !g_dump_go || InterlockedExchange(&g_dumped, 1)) return;
    g_dump_info = info;
    g_dump_thread = GetCurrentThreadId();
    SetEvent(g_dump_go);
    WaitForSingleObject(g_dump_done, 60000);
}

void WriteRunLine(const char* state, const char* step) {
    if (!g_run) return;
    SYSTEMTIME t;
    GetLocalTime(&t);
    char line[kRunFileSize];
    const int n = _snprintf_s(line, sizeof(line), _TRUNCATE,
                              "%lu %s %s %-40s %02u:%02u:%02u.%03u",
                              GetCurrentProcessId(), g_started, state, step ? step : "-",
                              t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    memset(g_run, ' ', kRunFileSize - 2);
    if (n > 0) memcpy(g_run, line, n);
    g_run[kRunFileSize - 2] = '\r';
    g_run[kRunFileSize - 1] = '\n';
}

LONG WINAPI UnhandledFilter(EXCEPTION_POINTERS* info) {
    WriteDump(info);
    WriteRunLine("CRASHED", g_step);
    if (g_dumped) {
        Logf("CRASH: the game hit a fault nothing handled -- a crash dump was written to %s "
             "(it stays on this PC; send it to the developer if asked)", g_dump_path);
    }
    return g_prev_filter ? g_prev_filter(info) : EXCEPTION_CONTINUE_SEARCH;
}

const char* CodeName(DWORD code) {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION:      return "ACCESS_VIOLATION";
    case EXCEPTION_ILLEGAL_INSTRUCTION:   return "ILLEGAL_INSTRUCTION";
    case EXCEPTION_INT_DIVIDE_BY_ZERO:    return "INT_DIVIDE_BY_ZERO";
    case EXCEPTION_STACK_OVERFLOW:        return "STACK_OVERFLOW";
    case EXCEPTION_PRIV_INSTRUCTION:      return "PRIV_INSTRUCTION";
    case EXCEPTION_IN_PAGE_ERROR:         return "IN_PAGE_ERROR";
    case 0xE06D7363:                      return "C++ exception";
    default:                              return "other";
    }
}

LONG CALLBACK Handler(EXCEPTION_POINTERS* info) {
    const EXCEPTION_RECORD* rec = info->ExceptionRecord;
    const DWORD code = rec->ExceptionCode;

    // C++ exceptions are thrown and handled routinely; only report real faults.
    if (code == 0xE06D7363 || code == DBG_PRINTEXCEPTION_C || code == 0x4001000A) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    // NOR A PROBE. The game itself asks IsBadReadPtr whether a pointer is readable
    // (Darkest.exe rva 0x269FE8, at the start of every fight since at least
    // 2026-10-10), and IsBadReadPtr finds out by faulting and catching it. Four of
    // those used up this reporter's four reports, so a real crash later in the
    // session was never written down -- and each showed as a red "!!! EXCEPTION".
    if (code == EXCEPTION_ACCESS_VIOLATION) {
        static uintptr_t probes[2] = {};
        if (!probes[0]) {
            if (HMODULE k = GetModuleHandleA("kernel32.dll"))
                probes[0] = reinterpret_cast<uintptr_t>(GetProcAddress(k, "IsBadReadPtr"));
            if (HMODULE k = GetModuleHandleA("kernelbase.dll"))
                probes[1] = reinterpret_cast<uintptr_t>(GetProcAddress(k, "IsBadReadPtr"));
        }
        const uintptr_t at = reinterpret_cast<uintptr_t>(rec->ExceptionAddress);
        for (uintptr_t p : probes) {
            if (p && at >= p && at < p + 0x200) return EXCEPTION_CONTINUE_SEARCH;
        }
    }
    // A thread out of stack never reaches the unhandled filter: the dump now,
    // before a log line that may need more stack than is left.
    if (code == EXCEPTION_STACK_OVERFLOW) {
        WriteDump(info);
        WriteRunLine("STACK-OVERFLOW", g_step);
    }
    if (InterlockedIncrement(&g_reported) > 4) {
        return EXCEPTION_CONTINUE_SEARCH;   // don't spam a crash loop
    }

    const uintptr_t at = reinterpret_cast<uintptr_t>(rec->ExceptionAddress);
    Logf("!!! EXCEPTION %s (0x%08lX) at %p", CodeName(code),
         static_cast<unsigned long>(code), reinterpret_cast<void*>(at));

    // The fault is often inside a system DLL (a CRT string call handed a null),
    // so name the module rather than assuming it is Darkest.exe.
    HMODULE mod = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(at), &mod) && mod) {
        char name[MAX_PATH] = {};
        GetModuleFileNameA(mod, name, MAX_PATH);
        const char* leaf = strrchr(name, '\\');
        Logf("      in module %s + 0x%llX", leaf ? leaf + 1 : name,
             static_cast<unsigned long long>(at - reinterpret_cast<uintptr_t>(mod)));
    }
    if (code == EXCEPTION_ACCESS_VIOLATION && rec->NumberParameters >= 2) {
        static const char* kOp[] = {"read", "write", "execute"};
        const ULONG_PTR op = rec->ExceptionInformation[0];
        Logf("      tried to %s address %p",
             op < 3 ? kOp[op] : "access",
             reinterpret_cast<void*>(rec->ExceptionInformation[1]));
    }
    if (info->ContextRecord) {
        const CONTEXT* c = info->ContextRecord;
        Logf("      rcx=%p rdx=%p r8=%p r9=%p rax=%p",
             reinterpret_cast<void*>(c->Rcx), reinterpret_cast<void*>(c->Rdx),
             reinterpret_cast<void*>(c->R8), reinterpret_cast<void*>(c->R9),
             reinterpret_cast<void*>(c->Rax));

        // Poor-man's stack walk: scan the stack for values that land inside
        // Darkest.exe's .text. Those are return addresses, and the first few
        // name the game function that made the call -- which is what we
        // actually want to look at in Ghidra.
        if (g_text_begin && c->Rsp) {
            Logf("      probable Darkest.exe return addresses (paste rva into Ghidra):");
            unsigned shown = 0;
            for (uintptr_t p = c->Rsp; p < c->Rsp + 0x800 && shown < 8; p += 8) {
                if (IsBadReadPtr(reinterpret_cast<void*>(p), 8)) break;
                const uintptr_t v = *reinterpret_cast<uintptr_t*>(p);
                if (v >= g_text_begin && v < g_text_end) {
                    Logf("         rva 0x%llX",
                         static_cast<unsigned long long>(v - g_base));
                    ++shown;
                }
            }
            if (!shown) Logf("         (none found)");
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

} // namespace

void InstallCrashInfo(int test_crash) {
    g_test_crash = test_crash;
    g_base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (g_base) {
        auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(g_base);
        auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(g_base + dos->e_lfanew);
        auto* sec = IMAGE_FIRST_SECTION(nt);
        for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
            if (memcmp(sec->Name, ".text", 5) == 0) {
                g_text_begin = g_base + sec->VirtualAddress;
                g_text_end = g_text_begin + sec->Misc.VirtualSize;
                break;
            }
        }
    }
    // First in the chain, so the fault is logged before anything else sees it.
    if (AddVectoredExceptionHandler(1, &Handler)) {
        Logf("crash reporter ON (logs faults, never swallows them)");
    } else {
        Logf("crash reporter: AddVectoredExceptionHandler failed");
    }

    GetModuleFileNameA(nullptr, g_dir, MAX_PATH);
    if (char* slash = strrchr(g_dir, '\\')) *slash = 0;

    // The real dbghelp, loaded now: nothing gets loaded during a crash.
    char sys[MAX_PATH] = {};
    const UINT len = GetSystemDirectoryA(sys, MAX_PATH);
    if (len && len < MAX_PATH - 16) {
        strncat_s(sys, "\\dbghelp.dll", _TRUNCATE);
        if (HMODULE h = LoadLibraryA(sys)) {
            g_dump = reinterpret_cast<DumpFn>(GetProcAddress(h, "MiniDumpWriteDump"));
        }
    }
    {
        SYSTEMTIME t;
        GetLocalTime(&t);
        sprintf_s(g_dump_path, "%s\\ddcoop-crash-%04u%02u%02u-%02u%02u%02u.dmp", g_dir,
                  t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
        sprintf_s(g_started, "%04u-%02u-%02u_%02u:%02u:%02u", t.wYear, t.wMonth, t.wDay,
                  t.wHour, t.wMinute, t.wSecond);
    }
    g_dump_go = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    g_dump_done = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    if (g_dump && g_dump_go && g_dump_done) {
        if (HANDLE th = CreateThread(nullptr, 256 * 1024, DumpWriter, nullptr, 0, nullptr)) {
            CloseHandle(th);
        }
    }

    // How did the last session end? Read before this one overwrites it.
    char run_path[MAX_PATH] = {};
    sprintf_s(run_path, "%s\\ddcoop-lastrun.txt", g_dir);
    HANDLE f = CreateFileA(run_path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        char last[kRunFileSize + 1] = {};
        DWORD got = 0;
        ReadFile(f, last, kRunFileSize, &got, nullptr);
        last[got] = 0;
        while (got && (last[got - 1] == ' ' || last[got - 1] == '\r' || last[got - 1] == '\n')) {
            last[--got] = 0;
        }
        if (got && !strstr(last, " clean ")) {
            Logf("LAST SESSION DID NOT CLOSE NORMALLY. What its game thread was doing last "
                 "(pid, started, how it ended, step, time): %s", last);
            if (strstr(last, " RUNNING ")) {
                Logf("   no crash was caught: it was killed, or died with no room left to "
                     "report it -- the step above is where");
            }
        }
        HANDLE map = CreateFileMappingA(f, nullptr, PAGE_READWRITE, 0, kRunFileSize, nullptr);
        if (map) {
            g_run = static_cast<char*>(MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, kRunFileSize));
            CloseHandle(map);
        }
        CloseHandle(f);
        WriteRunLine("RUNNING", g_step);
    }
}

void CrashTestFrame() {
    static unsigned frames = 0;
    if (!g_test_crash || ++frames != 300) return;
    Logf("test_crash=%d: crashing on purpose now", g_test_crash);
    CrashStep("test_crash");
    if (g_test_crash == 2) {
        Recurse(0);
    } else {
        *reinterpret_cast<volatile int*>(static_cast<uintptr_t>(0x10)) = 1;
    }
}

void CrashInfoOnGameThread() {
    static bool once = false;
    if (once) return;
    once = true;
    // Room for the reporter and the dump hand-off when this thread runs out.
    ULONG guarantee = 64 * 1024;
    SetThreadStackGuarantee(&guarantee);
    // Set from here, after the game's own start-up, so a filter of its own is
    // chained rather than lost.
    g_prev_filter = SetUnhandledExceptionFilter(UnhandledFilter);
    Logf("crash catcher ON: a crash writes ddcoop-crash-<time>.dmp beside this log%s",
         g_dump ? "" : " -- NOT AVAILABLE: dbghelp could not be loaded");
}

void CrashStep(const char* step) {
    if (step == g_step) return;
    g_step = step;
    WriteRunLine("RUNNING", step);
}

void CrashInfoCleanExit() {
    WriteRunLine("clean", "closed");
    if (g_run) FlushViewOfFile(g_run, kRunFileSize);
}

} // namespace ddc
