// save_isolation.cpp -- co-op saves in their own folder, and (optionally) every
// profile but one hidden from this process.

#include "save_isolation.h"

#include <windows.h>
#include <cstdio>
#include <cstring>
#include <cwchar>

#include "../../third_party/minhook/include/MinHook.h"
#include "log.h"

namespace ddc {
namespace {

int g_level = 0;
int g_keep = -1;
unsigned long g_hidden = 0;
unsigned long g_logged = 0;
constexpr unsigned long kMaxLogged = 60;

bool g_hooks_done = false;
int g_hooks_ok = 0;
bool g_redirect = false;
volatile LONG g_redirected = 0;
thread_local int t_no_redirect = 0;
constexpr size_t kBuf = 1024;

// The folder profile paths are sent to. Two buffers and a pointer, so the file
// hooks -- any thread, any moment -- never read a name half written.
wchar_t g_area_a[64] = L"DDCoop";
wchar_t g_area_b[64] = L"DDCoop";
const wchar_t* volatile g_area = g_area_a;
volatile LONG g_area_made = 0;
volatile LONG g_write_block = -1;
volatile LONG g_writes_blocked = 0;

using GetAttrExW_t = BOOL (WINAPI*)(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
using GetAttrW_t   = DWORD (WINAPI*)(LPCWSTR);
using CreateFileW_t = HANDLE (WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES,
                                       DWORD, DWORD, HANDLE);
using FindFirstExW_t = HANDLE (WINAPI*)(LPCWSTR, FINDEX_INFO_LEVELS, LPVOID,
                                        FINDEX_SEARCH_OPS, LPVOID, DWORD);
using FindFirstW_t = HANDLE (WINAPI*)(LPCWSTR, LPWIN32_FIND_DATAW);
using CreateDirW_t = BOOL (WINAPI*)(LPCWSTR, LPSECURITY_ATTRIBUTES);
using OnePathW_t = BOOL (WINAPI*)(LPCWSTR);
using MoveExW_t = BOOL (WINAPI*)(LPCWSTR, LPCWSTR, DWORD);
using MoveProgW_t = BOOL (WINAPI*)(LPCWSTR, LPCWSTR, LPPROGRESS_ROUTINE, LPVOID, DWORD);
using CreateFile2_t = HANDLE (WINAPI*)(LPCWSTR, DWORD, DWORD, DWORD,
                                       LPCREATEFILE2_EXTENDED_PARAMETERS);

GetAttrExW_t   g_orig_attr_ex = nullptr;
GetAttrW_t     g_orig_attr = nullptr;
CreateFileW_t  g_orig_create = nullptr;
FindFirstExW_t g_orig_find = nullptr;
FindFirstW_t   g_orig_find1 = nullptr;
CreateDirW_t   g_orig_mkdir = nullptr;
OnePathW_t     g_orig_rmdir = nullptr;
OnePathW_t     g_orig_delete = nullptr;
MoveExW_t      g_orig_move_ex = nullptr;
MoveProgW_t    g_orig_move_prog = nullptr;
CreateFile2_t  g_orig_create2 = nullptr;

bool IsSep(wchar_t c) { return c == L'\\' || c == L'/'; }

// "<docs>\Darkest\profile_<n>..." -> "<docs>\Darkest\DDCoop\profile_<n>..."
//
// Only the profile folders move. persist.options.json (the game's settings) sits
// at the Darkest root and stays shared, and Steam Cloud's own folder is named
// ...\262060\remote\profile_N, which does not match.
const wchar_t* RedirectPath(const wchar_t* path, wchar_t* buf) {
    if (!g_redirect || !path || t_no_redirect) return path;
    for (const wchar_t* p = path; *p; ++p) {
        if (!IsSep(*p)) continue;
        if (_wcsnicmp(p + 1, L"Darkest", 7) != 0 || !IsSep(p[8])) continue;
        const wchar_t* q = p + 8;
        while (IsSep(*q)) ++q;
        if (_wcsnicmp(q, L"profile_", 8) != 0 || q[8] < L'0' || q[8] > L'9') continue;
        // profile_9 is the Butcher's Circus profile, not a campaign slot. It
        // stays where it is, so the Circus keeps the player's progress.
        if (q[8] == L'9' && (q[9] == 0 || IsSep(q[9]))) return path;
        const size_t head = static_cast<size_t>((p + 9) - path);   // through "\Darkest\"
        const size_t tail = wcslen(q);
        const wchar_t* const kDir = g_area;
        const size_t kDirLen = wcslen(kDir);
        if (head + kDirLen + 1 + tail + 1 > kBuf) return path;
        wmemcpy(buf, path, head);
        wmemcpy(buf + head, kDir, kDirLen);
        // The folder has to exist before anything can be created inside it --
        // each level of it ("DDCoop", "DDCoop\joined", "DDCoop\joined\2").
        if (!g_area_made) {
            ++t_no_redirect;
            for (size_t i = 1; i <= kDirLen; ++i) {
                if (i != kDirLen && kDir[i] != L'\\') continue;
                buf[head + i] = 0;
                if (g_orig_mkdir) g_orig_mkdir(buf, nullptr); else CreateDirectoryW(buf, nullptr);
                if (i != kDirLen) buf[head + i] = L'\\';
            }
            --t_no_redirect;
            g_area_made = 1;
        }
        buf[head + kDirLen] = L'\\';
        wmemcpy(buf + head + kDirLen + 1, q, tail + 1);
        InterlockedIncrement(&g_redirected);
        return buf;
    }
    return path;
}

// Does this path name a profile directory that is NOT the one we keep?
//
// Matching is on the literal "profile_<n>" segment, and the number is parsed
// rather than compared as text, so profile_5 does not accidentally shield
// profile_50.
bool IsForeignProfile(const wchar_t* path) {
    if (!path || g_keep < 0 || !g_level) return false;
    const wchar_t* p = wcsstr(path, L"profile_");
    if (!p) return false;
    p += 8;
    if (*p < L'0' || *p > L'9') return false;
    int n = 0;
    while (*p >= L'0' && *p <= L'9') { n = n * 10 + (*p - L'0'); ++p; }
    // Level 1 logs every profile path, its own included; only level 2 hides.
    if (g_level == 1) return true;
    return n != g_keep;
}

// PROVE THE HOOK FIRES BEFORE BELIEVING ITS SILENCE: counted separately from
// the matches, so an empty log can be told apart from a hook that never ran.
unsigned long g_seen_calls = 0;
unsigned long g_seen_save_like = 0;
unsigned long g_seen_content = 0;

void CountCall(const wchar_t* path) {
    if (!g_level) return;
    ++g_seen_calls;
    if (path && (wcsstr(path, L"remote") || wcsstr(path, L"persist.") ||
                 wcsstr(path, L"workshop") || wcsstr(path, L"profile"))) {
        ++g_seen_save_like;
        // Enumerating mods (project.xml, preview_icon, modfiles.txt) happens for
        // every subscribed mod; reading a mod's CONTENT only when a campaign
        // applies it, which is the question worth answering.
        const bool workshop = wcsstr(path, L"workshop") != nullptr;
        const bool listing_only =
            wcsstr(path, L"project.xml") || wcsstr(path, L"preview_icon") ||
            wcsstr(path, L"modfiles.txt");
        if (workshop && !listing_only && g_seen_content < 60) {
            ++g_seen_content;
            char c[300] = {};
            WideCharToMultiByte(CP_UTF8, 0, path, -1, c, sizeof(c) - 1, nullptr, nullptr);
            LogV("MOD CONTENT READ: %s", c);
        }
        if (g_seen_save_like <= 20) {
            char narrow[300] = {};
            WideCharToMultiByte(CP_UTF8, 0, path, -1, narrow, sizeof(narrow) - 1, nullptr,
                                nullptr);
            LogV("save-path: %s", narrow);
        }
    }
    if (g_seen_calls == 200 || g_seen_calls == 5000 || g_seen_calls == 40000) {
        LogV("save-isolation: %lu file calls, %lu save-like, %lu MOD CONTENT reads",
             g_seen_calls, g_seen_save_like, g_seen_content);
    }
}

void Note(const wchar_t* path, const char* api, bool hidden) {
    if (g_logged >= kMaxLogged) return;
    ++g_logged;
    char narrow[260] = {};
    WideCharToMultiByte(CP_UTF8, 0, path, -1, narrow, sizeof(narrow) - 1, nullptr, nullptr);
    LogV("save-isolation: %s %s  %s", api, hidden ? "HIDDEN" : "seen", narrow);
    if (g_logged == kMaxLogged) Logf("save-isolation: log limit reached");
}

// ONE GAME PER CAMPAIGN FOLDER. A campaign another running game on this PC has
// open may be read here but never changed: two games writing one save folder is
// how a campaign is destroyed. The path is the one after redirecting, so it names
// a folder of this process's own save area.
bool WriteBlocked(const wchar_t* path) {
    const LONG slot = g_write_block;
    if (slot < 0 || !path) return false;
    for (const wchar_t* p = wcsstr(path, L"profile_"); p; p = wcsstr(p + 1, L"profile_")) {
        const wchar_t* d = p + 8;
        if (*d < L'0' || *d > L'9') continue;
        int n = 0;
        while (*d >= L'0' && *d <= L'9') { n = n * 10 + (*d - L'0'); ++d; }
        if (n != slot || !(*d == 0 || IsSep(*d))) continue;
        // ...\profile_N itself, or anything inside it. Not "profile_N.incoming".
        if (wcsstr(path, L"DDCoop") == nullptr) continue;
        if (InterlockedIncrement(&g_writes_blocked) == 1) {
            char narrow[260] = {};
            WideCharToMultiByte(CP_UTF8, 0, path, -1, narrow, sizeof(narrow) - 1, nullptr,
                                nullptr);
            Logf("co-op saves: REFUSED a write to %s -- another running game has this "
                 "campaign open (further refusals are counted, not listed)", narrow);
        }
        SetLastError(ERROR_ACCESS_DENIED);
        return true;
    }
    return false;
}

bool Changes(DWORD access, DWORD disp) {
    if (access & (GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA | FILE_APPEND_DATA | DELETE)) {
        return true;
    }
    return disp == CREATE_ALWAYS || disp == CREATE_NEW || disp == TRUNCATE_EXISTING ||
           disp == OPEN_ALWAYS;
}

bool Hide(const wchar_t* path, const char* api) {
    if (!IsForeignProfile(path)) return false;
    Note(path, api, g_level >= 2);
    if (g_level < 2) return false;
    ++g_hidden;
    SetLastError(ERROR_FILE_NOT_FOUND);
    return true;
}

BOOL WINAPI GetAttrExDetour(LPCWSTR path, GET_FILEEX_INFO_LEVELS lvl, LPVOID out) {
    wchar_t b[kBuf];
    path = RedirectPath(path, b);
    CountCall(path);
    if (Hide(path, "GetFileAttributesExW")) return FALSE;
    return g_orig_attr_ex ? g_orig_attr_ex(path, lvl, out) : FALSE;
}

DWORD WINAPI GetAttrDetour(LPCWSTR path) {
    wchar_t b[kBuf];
    path = RedirectPath(path, b);
    CountCall(path);
    if (Hide(path, "GetFileAttributesW")) return INVALID_FILE_ATTRIBUTES;
    return g_orig_attr ? g_orig_attr(path) : INVALID_FILE_ATTRIBUTES;
}

HANDLE WINAPI CreateFileDetour(LPCWSTR path, DWORD access, DWORD share,
                               LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD flags,
                               HANDLE tmpl) {
    wchar_t b[kBuf];
    path = RedirectPath(path, b);
    CountCall(path);
    // Reads only: a write to a foreign profile would be a bug worth seeing, so it
    // is logged and passed through.
    const bool writing = (access & (GENERIC_WRITE | FILE_WRITE_DATA)) != 0;
    if (!writing && Hide(path, "CreateFileW")) return INVALID_HANDLE_VALUE;
    if (Changes(access, disp) && WriteBlocked(path)) return INVALID_HANDLE_VALUE;
    return g_orig_create ? g_orig_create(path, access, share, sa, disp, flags, tmpl)
                         : INVALID_HANDLE_VALUE;
}

HANDLE WINAPI CreateFile2Detour(LPCWSTR path, DWORD access, DWORD share, DWORD disp,
                                LPCREATEFILE2_EXTENDED_PARAMETERS ext) {
    wchar_t b[kBuf];
    path = RedirectPath(path, b);
    const bool writing = (access & (GENERIC_WRITE | FILE_WRITE_DATA)) != 0;
    if (!writing && Hide(path, "CreateFile2")) return INVALID_HANDLE_VALUE;
    if (Changes(access, disp) && WriteBlocked(path)) return INVALID_HANDLE_VALUE;
    return g_orig_create2 ? g_orig_create2(path, access, share, disp, ext)
                          : INVALID_HANDLE_VALUE;
}

HANDLE WINAPI FindFirstExDetour(LPCWSTR path, FINDEX_INFO_LEVELS lvl, LPVOID data,
                                FINDEX_SEARCH_OPS op, LPVOID filter, DWORD flags) {
    wchar_t b[kBuf];
    path = RedirectPath(path, b);
    CountCall(path);
    if (Hide(path, "FindFirstFileExW")) return INVALID_HANDLE_VALUE;
    return g_orig_find ? g_orig_find(path, lvl, data, op, filter, flags)
                       : INVALID_HANDLE_VALUE;
}

HANDLE WINAPI FindFirstDetour(LPCWSTR path, LPWIN32_FIND_DATAW data) {
    wchar_t b[kBuf];
    path = RedirectPath(path, b);
    if (Hide(path, "FindFirstFileW")) return INVALID_HANDLE_VALUE;
    return g_orig_find1 ? g_orig_find1(path, data) : INVALID_HANDLE_VALUE;
}

BOOL WINAPI CreateDirDetour(LPCWSTR path, LPSECURITY_ATTRIBUTES sa) {
    wchar_t b[kBuf];
    path = RedirectPath(path, b);
    if (WriteBlocked(path)) return FALSE;
    return g_orig_mkdir ? g_orig_mkdir(path, sa) : FALSE;
}

BOOL WINAPI RemoveDirDetour(LPCWSTR path) {
    wchar_t b[kBuf];
    path = RedirectPath(path, b);
    if (WriteBlocked(path)) return FALSE;
    return g_orig_rmdir ? g_orig_rmdir(path) : FALSE;
}

BOOL WINAPI DeleteFileDetour(LPCWSTR path) {
    wchar_t b[kBuf];
    path = RedirectPath(path, b);
    if (WriteBlocked(path)) return FALSE;
    return g_orig_delete ? g_orig_delete(path) : FALSE;
}

BOOL WINAPI MoveExDetour(LPCWSTR from, LPCWSTR to, DWORD flags) {
    wchar_t b1[kBuf], b2[kBuf];
    from = RedirectPath(from, b1);
    to = RedirectPath(to, b2);
    if (WriteBlocked(from) || WriteBlocked(to)) return FALSE;
    return g_orig_move_ex ? g_orig_move_ex(from, to, flags) : FALSE;
}

BOOL WINAPI MoveProgDetour(LPCWSTR from, LPCWSTR to, LPPROGRESS_ROUTINE r, LPVOID d,
                           DWORD flags) {
    wchar_t b1[kBuf], b2[kBuf];
    from = RedirectPath(from, b1);
    to = RedirectPath(to, b2);
    if (WriteBlocked(from) || WriteBlocked(to)) return FALSE;
    return g_orig_move_prog ? g_orig_move_prog(from, to, r, d, flags) : FALSE;
}

// Hook the KernelBase export, kernel32 only as a fallback: on modern Windows the
// real implementations live in KernelBase and kernel32 forwards, and the CRT
// calls through its own imports -- an inline hook on the export catches every
// caller. One module per function, so no call is counted or rewritten twice by
// nested detours.
template <typename Fn>
bool HookExport(const char* func, void* detour, Fn* original) {
    const char* modules[] = {"kernelbase.dll", "kernel32.dll"};
    for (const char* mod : modules) {
        HMODULE h = GetModuleHandleA(mod);
        if (!h) continue;
        void* target = reinterpret_cast<void*>(GetProcAddress(h, func));
        if (!target) continue;
        void* orig = nullptr;
        if (MH_CreateHook(target, detour, &orig) != MH_OK) continue;
        if (MH_EnableHook(target) != MH_OK) continue;
        *original = reinterpret_cast<Fn>(orig);
        return true;
    }
    return false;
}

bool EnsureHooks() {
    if (g_hooks_done) return g_hooks_ok > 0;
    g_hooks_done = true;
    const MH_STATUS init = MH_Initialize();
    if (init != MH_OK && init != MH_ERROR_ALREADY_INITIALIZED) return false;
    // CreateDirectoryW first: the redirect uses it to make the co-op folder.
    g_hooks_ok += HookExport("CreateDirectoryW", &CreateDirDetour, &g_orig_mkdir) ? 1 : 0;
    g_hooks_ok += HookExport("GetFileAttributesExW", &GetAttrExDetour, &g_orig_attr_ex) ? 1 : 0;
    g_hooks_ok += HookExport("GetFileAttributesW", &GetAttrDetour, &g_orig_attr) ? 1 : 0;
    g_hooks_ok += HookExport("CreateFileW", &CreateFileDetour, &g_orig_create) ? 1 : 0;
    g_hooks_ok += HookExport("CreateFile2", &CreateFile2Detour, &g_orig_create2) ? 1 : 0;
    g_hooks_ok += HookExport("FindFirstFileExW", &FindFirstExDetour, &g_orig_find) ? 1 : 0;
    g_hooks_ok += HookExport("FindFirstFileW", &FindFirstDetour, &g_orig_find1) ? 1 : 0;
    g_hooks_ok += HookExport("RemoveDirectoryW", &RemoveDirDetour, &g_orig_rmdir) ? 1 : 0;
    g_hooks_ok += HookExport("DeleteFileW", &DeleteFileDetour, &g_orig_delete) ? 1 : 0;
    g_hooks_ok += HookExport("MoveFileExW", &MoveExDetour, &g_orig_move_ex) ? 1 : 0;
    g_hooks_ok += HookExport("MoveFileWithProgressW", &MoveProgDetour, &g_orig_move_prog) ? 1 : 0;
    return g_hooks_ok > 0;
}

} // namespace

ScopedNoRedirect::ScopedNoRedirect() { ++t_no_redirect; }
ScopedNoRedirect::~ScopedNoRedirect() { --t_no_redirect; }

bool InstallSaveRedirect(bool on) {
    if (!on) return false;
    // Every file API the game saves through is hooked before redirecting is
    // switched on, so no call can see the old folder once the switch is made.
    // All eleven are needed: a save that could be read from one folder and
    // written to another would be worse than no redirect at all.
    if (!EnsureHooks() || !g_orig_mkdir || !g_orig_create || !g_orig_find ||
        !g_orig_attr_ex || !g_orig_delete || !g_orig_move_ex) {
        return false;
    }
    g_redirect = true;
    return true;
}

void SetSaveArea(const wchar_t* subdir) {
    if (!subdir || !subdir[0]) return;
    wchar_t* other = (g_area == g_area_a) ? g_area_b : g_area_a;
    wcsncpy_s(other, 64, subdir, _TRUNCATE);
    g_area = other;
    g_area_made = 0;
}

void SetSaveWriteBlock(int slot) { g_write_block = slot; }
unsigned long SaveWritesBlocked() { return static_cast<unsigned long>(g_writes_blocked); }

void ReportSaveRedirect() {
    if (g_redirect) {
        char area[96] = {};
        WideCharToMultiByte(CP_UTF8, 0, g_area, -1, area, sizeof(area) - 1, nullptr, nullptr);
        Logf("co-op saves: ON -- every profile folder is Documents\\Darkest\\%s\\"
             "profile_N (%d/11 file APIs hooked, %ld path(s) redirected so far). The "
             "game's own saves are not read or written",
             area, g_hooks_ok, static_cast<long>(g_redirected));
    } else {
        Logf("co-op saves: OFF -- the game uses its normal save folders (%d/11 file "
             "APIs hooked)", g_hooks_ok);
    }
}

bool SaveRedirectOn() { return g_redirect; }

bool InstallSaveIsolation(int level, int keep_profile) {
    if (level <= 0) return false;
    if (!EnsureHooks()) {
        Logf("save-isolation: could not hook any file API -- not installed");
        return false;
    }
    g_keep = keep_profile;
    g_level = level;
    Logf("save-isolation ON  level %d, keeping profile_%d -- %s", level, keep_profile,
         level >= 2 ? "other profiles are HIDDEN from this process"
                    : "logging which save paths are asked for, hiding nothing");
    return true;
}

void SetSaveIsolationKeep(int keep_profile) { g_keep = keep_profile; }

unsigned long SaveIsolationHidden() { return g_hidden; }

} // namespace ddc
