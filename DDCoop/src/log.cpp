#include "log.h"
#include "shared_log.h"

#include <windows.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <io.h>
#include <share.h>
#include <string>

namespace ddc {
namespace {

FILE* g_file = nullptr;
FILE* g_con = nullptr;        // [log] window: the same lines, live, in a window
HANDLE g_con_handle = INVALID_HANDLE_VALUE;   // ...for its colours
char g_path[MAX_PATH] = {};

// ddcoop.ini beside the game (the log opens before the mod reads its settings).
const char* IniPathForLog() {
    static char ini[MAX_PATH] = {};
    if (!ini[0]) {
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
    }
    return ini;
}
CRITICAL_SECTION g_lock;
bool g_lock_ready = false;
bool g_verbose = false;

void Stamp(char* out, size_t n) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    snprintf(out, n, "%02d:%02d:%02d.%03d", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
}

// COLOURS IN THE LOG WINDOW (2026-10-23, user: "critical stuff like desyncs are
// red, warnings are yellow, and white is normal stuff"). Only the window: the
// file stays plain text, so a bug report reads the same in any editor. A line's
// colour comes from what it says -- whole phrases, not single words: "resync ON
// ... FIX DESYNC" at startup is not a desync.
enum class Shade { Normal, Warning, Critical, Detail };

bool Says(const char* lower, const char* const* phrases) {
    for (const char* const* p = phrases; *p; ++p) {
        if (strstr(lower, *p)) return true;
    }
    return false;
}

Shade ShadeOf(const char* text, bool detail) {
    static const char* const kCritical[] = {
        "desync fix was requested", "pressed fix desync", "asked the host to re-sync",
        "no longer the same", " differs", "disagree", "lost (", "bad framing",
        "mismatch", "not where this build", "dropping the connection", "unsupported",
        "proven stuck", "refused a write", "!!!", "exception", "fatal", "error", "failed",
        nullptr};
    static const char* const kWarning[] = {
        "stopped following", "not following", "not replayed", "refused", "could not",
        "warning", "dropped", "invalid", "giving up", "not reloading", "another running game",
        "mid-resync", "still differs", nullptr};
    char lower[512];
    size_t i = 0;
    for (; text[i] && i < sizeof(lower) - 1; ++i) {
        const char c = text[i];
        lower[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    }
    lower[i] = 0;
    if (Says(lower, kCritical)) return Shade::Critical;
    if (Says(lower, kWarning)) return Shade::Warning;
    return detail ? Shade::Detail : Shade::Normal;
}

WORD ColourOf(Shade s) {
    switch (s) {
    case Shade::Critical: return FOREGROUND_RED | FOREGROUND_INTENSITY;
    case Shade::Warning:  return FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_INTENSITY;
    case Shade::Detail:   return FOREGROUND_INTENSITY;                       // dim grey
    default:              return FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE;
    }
}

// THE WINDOW HIDES ADDRESSES (2026-10-23, user: "displaying IPs can be dangerous
// if someone is streaming"). Every IPv4 address but this PC's own 127.0.0.1 is
// shown as <ip>; the file keeps them (a bug report masks them itself).
std::string HideAddresses(const char* text) {
    std::string out;
    const char* p = text;
    while (*p) {
        // a.b.c.d with 1-3 digits each, not inside a longer number
        const bool start = (*p >= '0' && *p <= '9') &&
                           (p == text || !((p[-1] >= '0' && p[-1] <= '9') || p[-1] == '.'));
        if (start) {
            const char* q = p;
            int parts = 0;
            for (; parts < 4; ++parts) {
                int digits = 0;
                while (digits < 3 && *q >= '0' && *q <= '9') { ++q; ++digits; }
                if (!digits) break;
                if (parts < 3) {
                    if (*q != '.') break;
                    ++q;
                }
            }
            if (parts == 4 && !(*q >= '0' && *q <= '9')) {
                const std::string ip(p, q);
                out += ip == "127.0.0.1" ? ip : "<ip>";
                p = q;
                continue;
            }
        }
        out += *p++;
    }
    return out;
}

// One finished line to every sink. Caller holds g_lock. detail: a LogV line.
void EmitLine(const char* ts, const char* text, bool detail) {
    fprintf(g_file, "[%s] %s\n", ts, text);
    fflush(g_file);
    if (!detail) SharedLogLine(ts, text);
    if (g_con) {
        const std::string shown = HideAddresses(text);
        const Shade s = ShadeOf(text, detail);
        if (g_con_handle != INVALID_HANDLE_VALUE) {
            fflush(g_con);
            SetConsoleTextAttribute(g_con_handle, ColourOf(s));
        }
        fprintf(g_con, "[%s] %s\n", ts, shown.c_str());
        fflush(g_con);
        if (g_con_handle != INVALID_HANDLE_VALUE && s != Shade::Normal) {
            SetConsoleTextAttribute(g_con_handle, ColourOf(Shade::Normal));
        }
    }
}

// Caller holds g_lock.
void EmitV(bool detail, const char* fmt, va_list ap) {
    char ts[32];
    Stamp(ts, sizeof(ts));
    char stack[2048];
    va_list copy;
    va_copy(copy, ap);
    const int n = vsnprintf(stack, sizeof(stack), fmt, copy);
    va_end(copy);
    if (n < 0) return;
    if (static_cast<size_t>(n) < sizeof(stack)) {
        EmitLine(ts, stack, detail);
        return;
    }
    // A long line -- format it again at full size.
    char* big = static_cast<char*>(malloc(static_cast<size_t>(n) + 1));
    if (!big) return;
    vsnprintf(big, static_cast<size_t>(n) + 1, fmt, ap);
    EmitLine(ts, big, detail);
    free(big);
}

} // namespace

void LogOpen(const char* tag) {
    if (!g_lock_ready) {
        InitializeCriticalSection(&g_lock);
        g_lock_ready = true;
    }
    char path[MAX_PATH];
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    char* slash = strrchr(path, '\\');
    if (slash) *(slash + 1) = 0;
    // ONE LOG PER ROLE, so both sides can run from ONE game install.
    //
    // The project used two full copies of the game -- DarkestDungeon and
    // DarkestDungeon2 -- which is fine for development and absurd to ask of
    // anyone downloading a mod. The single-instance check is already bypassed, so
    // the only things that actually forced the split were shared per-process
    // files: this log, which two processes would interleave and truncate, and the
    // per-side ini values.
    char role[16] = {};
    GetEnvironmentVariableA("DD_COOP_ROLE", role, sizeof(role));
    if (role[0]) {
        char leaf[32] = {};
        sprintf_s(leaf, sizeof(leaf), "ddcoop-%s.log", role);
        strncat_s(path, leaf, _TRUNCATE);
    } else {
        strncat_s(path, "ddcoop.log", _TRUNCATE);
    }
    // _SH_DENYWR rather than fopen(): the default share mode locks the file so
    // hard that the log cannot be tailed while the game is running, which is
    // exactly when it is worth reading.
    g_file = _fsopen(path, "a", _SH_DENYWR);
    strncpy_s(g_path, path, _TRUNCATE);
    Logf("=== DDCoop probe attached (%s) ===", tag);
}

// THE GAME QUITTING MUST NEVER WAIT ON THIS (2026-11-10, report: "the host has to
// close the game"). At process exit Windows ends every other thread wherever it
// stands -- a net or log thread can be ended INSIDE Logf, holding g_lock, which then
// never comes free: the old EnterCriticalSection here waited for good and the game
// hung on quit. The host logs most, so it hung most. Now the lock is only tried;
// held, the log is left as it is (every line is already flushed).
void LogClose() {
    if (g_file) {
        if (!TryEnterCriticalSection(&g_lock)) return;
        fputs("=== DDCoop detached ===\n", g_file);   // the file only: a console write can block
        fclose(g_file);
        g_file = nullptr;
        g_con = nullptr;   // not closed: the console goes with the process, and closing it can block
        LeaveCriticalSection(&g_lock);
    }
}

// A LIVE LOG WINDOW, opened with the game for every player ([log] window, on by
// default; 2026-10-23 -- until then a test-only [diag] console=1).
//
// Two ways a console attached to the game process can hurt the game, both
// closed off here:
//  - closing a console window ends the process that owns it -- the game. The
//    window's Close item is removed; it goes away with the game.
//  - QuickEdit: clicking into a console starts a text selection, and while it
//    is up every write to the console BLOCKS -- every thread that logs would
//    stall holding g_lock. QuickEdit is switched off for this console.
//
// SECOND, AFTER THE GAME'S OWN WINDOW (user, 2026-10-23). Opened earlier, the
// console was the process's first window: it took focus and the front, and the
// mod's own search for the game window found it instead of the game. So it waits
// for SDL_CreateWindow (window_label.cpp), and focus goes back to whatever had it.
volatile LONG g_con_wanted = 0, g_game_window = 0, g_con_opened = 0;

void OpenConsoleNow();

void LogSetConsole(bool on) {
    if (!on || !g_file) return;
    InterlockedExchange(&g_con_wanted, 1);
    if (g_game_window) OpenConsoleNow();
}

void LogGameWindowReady() {
    InterlockedExchange(&g_game_window, 1);
    if (g_con_wanted) OpenConsoleNow();
}

void OpenConsoleNow() {
    if (InterlockedExchange(&g_con_opened, 1)) return;     // once, from either side
    const HWND front = GetForegroundWindow();
    if (!AllocConsole()) {
        Logf("console: could not open a log window (error %lu) -- the file log is unaffected",
             GetLastError());
        return;
    }
    char title[MAX_PATH + 32];
    sprintf_s(title, sizeof(title), "DD Co-op log -- %s", g_path);
    SetConsoleTitleA(title);
    if (HWND w = GetConsoleWindow()) {
        if (HMENU m = GetSystemMenu(w, FALSE)) DeleteMenu(m, SC_CLOSE, MF_BYCOMMAND);
    }
    HANDLE in = CreateFileA("CONIN$", GENERIC_READ | GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (in != INVALID_HANDLE_VALUE) {
        DWORD mode = 0;
        if (GetConsoleMode(in, &mode)) {
            SetConsoleMode(in, (mode | ENABLE_EXTENDED_FLAGS) & ~ENABLE_QUICK_EDIT_MODE);
        }
        CloseHandle(in);
    }
    FILE* con = nullptr;
    if (fopen_s(&con, "CONOUT$", "w") != 0 || !con) {
        Logf("console: log window opened but could not be written to -- the file log is unaffected");
        FreeConsole();
        return;
    }
    EnterCriticalSection(&g_lock);
    g_con = con;
    g_con_handle = reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(con)));
    LeaveCriticalSection(&g_lock);
    // the game keeps the front -- except a test game running in the background
    if (front && !GetPrivateProfileIntA("diag", "background_window", 0, IniPathForLog())) SetForegroundWindow(front);
    Logf("console: this window shows the co-op log live (also saved to %s). It closes "
         "with the game. To stop it opening, set window=0 under [log] in ddcoop.ini", g_path);
}

void Logf(const char* fmt, ...) {
    if (!g_file) return;
    EnterCriticalSection(&g_lock);
    va_list ap;
    va_start(ap, fmt);
    if (g_file) EmitV(false, fmt, ap);
    va_end(ap);
    LeaveCriticalSection(&g_lock);
}

void LogSetVerbose(bool on) {
    g_verbose = on;
    Logf("log: %s", on ? "VERBOSE -- every battle state and per-frame probe is written"
                       : "compact");
}

bool LogVerbose() { return g_verbose; }

void LogV(const char* fmt, ...) {
    if (!g_file || !g_verbose) return;
    EnterCriticalSection(&g_lock);
    va_list ap;
    va_start(ap, fmt);
    if (g_file) EmitV(true, fmt, ap);
    va_end(ap);
    LeaveCriticalSection(&g_lock);
}

void LogHex(const char* label, const void* data, size_t len) {
    if (!g_file || !data) return;
    const unsigned char* p = static_cast<const unsigned char*>(data);
    const size_t shown = len > 256 ? 256 : len;
    EnterCriticalSection(&g_lock);
    fprintf(g_file, "         %s (%zu bytes)%s\n", label, len, len > shown ? " [truncated]" : "");
    for (size_t i = 0; i < shown; i += 16) {
        fprintf(g_file, "           %04zx  ", i);
        for (size_t j = 0; j < 16; ++j) {
            if (i + j < shown) fprintf(g_file, "%02x ", p[i + j]);
            else fputs("   ", g_file);
        }
        fputc(' ', g_file);
        for (size_t j = 0; j < 16 && i + j < shown; ++j) {
            unsigned char c = p[i + j];
            fputc((c >= 32 && c < 127) ? c : '.', g_file);
        }
        fputc('\n', g_file);
    }
    fflush(g_file);
    LeaveCriticalSection(&g_lock);
}

} // namespace ddc
