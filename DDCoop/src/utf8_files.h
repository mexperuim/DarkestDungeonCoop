#pragma once
#ifdef __cplusplus

// FILES AND FOLDERS, WHATEVER THEY ARE CALLED: Documents, and the game's own folder.
//
// Build.ps1 puts this file in front of every source file (/FI), so nobody has to remember it.
//
// Windows' "A" functions use the PC's own code page. A user name with letters outside it (a
// Cyrillic or Chinese name on an English Windows, a Polish one on a German Windows) comes back
// with question marks, and no file can be made under such a path. The game asks in Unicode, so
// it works there; the mod has to as well.
//
// Every path in the mod is UTF-8, and the names below are these functions. A path that is not valid UTF-8 (one another module built with an "A" function) is
// read in the PC's code page.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>   // before windows.h, for the files that need it
#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
#include <share.h>
#include <cstdio>
#include <cstring>
#include <string>

namespace ddc::u8 {

inline std::wstring Wide(const char* s) {
    if (!s) return {};
    UINT cp = CP_UTF8;
    int n = MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, s, -1, nullptr, 0);
    if (n <= 0) {
        cp = CP_ACP;
        n = MultiByteToWideChar(cp, 0, s, -1, nullptr, 0);
    }
    std::wstring w(n > 0 ? static_cast<size_t>(n) : 1, L'\0');
    if (n > 0) MultiByteToWideChar(cp, 0, s, -1, w.data(), n);
    w.resize(wcslen(w.c_str()));
    return w;
}

// False (and "" in `out`) when it does not fit: a cut path would name another file.
inline bool Narrow(const wchar_t* w, char* out, size_t cap) {
    if (!out || !cap) return false;
    if (WideCharToMultiByte(CP_UTF8, 0, w, -1, out, static_cast<int>(cap), nullptr, nullptr) > 0) {
        return true;
    }
    out[0] = '\0';
    return false;
}

inline HANDLE CreateFile_(const char* p, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa,
                          DWORD disp, DWORD flags, HANDLE t) {
    return CreateFileW(Wide(p).c_str(), access, share, sa, disp, flags, t);
}
inline BOOL DeleteFile_(const char* p) { return DeleteFileW(Wide(p).c_str()); }
inline BOOL CreateDirectory_(const char* p, LPSECURITY_ATTRIBUTES sa) {
    return CreateDirectoryW(Wide(p).c_str(), sa);
}
inline BOOL RemoveDirectory_(const char* p) { return RemoveDirectoryW(Wide(p).c_str()); }
inline BOOL MoveFile_(const char* a, const char* b) {
    return MoveFileW(Wide(a).c_str(), Wide(b).c_str());
}
inline BOOL MoveFileEx_(const char* a, const char* b, DWORD f) {
    return MoveFileExW(Wide(a).c_str(), Wide(b).c_str(), f);
}
inline BOOL CopyFile_(const char* a, const char* b, BOOL keep) {
    return CopyFileW(Wide(a).c_str(), Wide(b).c_str(), keep);
}
inline DWORD GetFileAttributes_(const char* p) { return GetFileAttributesW(Wide(p).c_str()); }
inline BOOL GetFileAttributesEx_(const char* p, GET_FILEEX_INFO_LEVELS l, void* out) {
    return GetFileAttributesExW(Wide(p).c_str(), l, out);
}
inline void Found(const WIN32_FIND_DATAW& w, WIN32_FIND_DATAA* a) {
    a->dwFileAttributes = w.dwFileAttributes;
    a->ftCreationTime = w.ftCreationTime;
    a->ftLastAccessTime = w.ftLastAccessTime;
    a->ftLastWriteTime = w.ftLastWriteTime;
    a->nFileSizeHigh = w.nFileSizeHigh;
    a->nFileSizeLow = w.nFileSizeLow;
    a->cAlternateFileName[0] = '\0';
    Narrow(w.cFileName, a->cFileName, sizeof(a->cFileName));
}
inline HANDLE FindFirstFile_(const char* p, WIN32_FIND_DATAA* fd) {
    WIN32_FIND_DATAW w{};
    const HANDLE h = FindFirstFileW(Wide(p).c_str(), &w);
    if (h != INVALID_HANDLE_VALUE) Found(w, fd);
    return h;
}
inline BOOL FindNextFile_(HANDLE h, WIN32_FIND_DATAA* fd) {
    WIN32_FIND_DATAW w{};
    if (!FindNextFileW(h, &w)) return FALSE;
    Found(w, fd);
    return TRUE;
}
inline errno_t FOpen(FILE** f, const char* p, const char* mode) {
    return _wfopen_s(f, Wide(p).c_str(), Wide(mode).c_str());
}

inline FILE* FSOpen(const char* p, const char* mode, int share) {
    return _wfsopen(Wide(p).c_str(), Wide(mode).c_str(), share);
}
// 0 and "" when it does not fit.
inline DWORD GetModuleFileName_(HMODULE m, char* out, DWORD cap) {
    wchar_t w[MAX_PATH] = {};
    const DWORD n = GetModuleFileNameW(m, w, MAX_PATH);
    if (n == 0 || n >= MAX_PATH || !Narrow(w, out, cap)) {
        if (out && cap) out[0] = '\0';
        return 0;
    }
    return static_cast<DWORD>(strlen(out));
}
inline HINSTANCE ShellExecute_(HWND h, const char* verb, const char* file, const char* args,
                               const char* dir, INT show) {
    return ShellExecuteW(h, verb ? Wide(verb).c_str() : nullptr, Wide(file).c_str(),
                         args ? Wide(args).c_str() : nullptr, dir ? Wide(dir).c_str() : nullptr, show);
}

// Start a program. env: a Unicode environment block, or null for this process's own.
bool StartProgram(const wchar_t* exe, const wchar_t* command, const wchar_t* env, const wchar_t* dir,
                  DWORD* pid);

#ifdef DDCOOP_DEV
void TestDocumentsForTheGame();   // DD_TEST_DOCUMENTS: the game gets that folder too (DllMain)
#endif

// The game's own folder for documents, as the game asks Windows for it.
// False when Windows gives none.
bool DocumentsFolder(char* out, size_t cap);

// The .ini functions take a path in Unicode but keep the VALUES' bytes as they are: those files
// were written in the PC's code page and are still read by older versions of the mod.
DWORD IniRead(const char* section, const char* key, const char* fallback, char* out, DWORD cap,
              const char* file);
BOOL IniWrite(const char* section, const char* key, const char* value, const char* file);
UINT IniInt(const char* section, const char* key, INT fallback, const char* file);

}  // namespace ddc::u8

#define CreateFileA ::ddc::u8::CreateFile_
#define DeleteFileA ::ddc::u8::DeleteFile_
#define CreateDirectoryA ::ddc::u8::CreateDirectory_
#define RemoveDirectoryA ::ddc::u8::RemoveDirectory_
#define MoveFileA ::ddc::u8::MoveFile_
#define MoveFileExA ::ddc::u8::MoveFileEx_
#define CopyFileA ::ddc::u8::CopyFile_
#define GetFileAttributesA ::ddc::u8::GetFileAttributes_
#define GetFileAttributesExA ::ddc::u8::GetFileAttributesEx_
#define FindFirstFileA ::ddc::u8::FindFirstFile_
#define FindNextFileA ::ddc::u8::FindNextFile_
#define fopen_s ::ddc::u8::FOpen
#define _fsopen ::ddc::u8::FSOpen
#define GetModuleFileNameA ::ddc::u8::GetModuleFileName_
#define ShellExecuteA ::ddc::u8::ShellExecute_
#define GetPrivateProfileStringA ::ddc::u8::IniRead
#define GetPrivateProfileIntA ::ddc::u8::IniInt
#define WritePrivateProfileStringA ::ddc::u8::IniWrite

#endif  // __cplusplus
