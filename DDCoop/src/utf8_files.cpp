// utf8_files.cpp -- see utf8_files.h.


#include <vector>

#include "iat.h"

namespace ddc::u8 {

bool DocumentsFolder(char* out, size_t cap) {
    if (!out || !cap) return false;
    out[0] = '\0';
#ifdef DDCOOP_DEV
    // DEVELOPER TEST ONLY: DD_TEST_DOCUMENTS stands in for the folder Windows would name -- for
    // the game too (save_isolation.cpp), so a run can live under any name.
    wchar_t test[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(L"DD_TEST_DOCUMENTS", test, MAX_PATH);
    if (n > 0 && n < MAX_PATH) return Narrow(test, out, cap);
#endif
    wchar_t docs[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, docs))) {
        const DWORD n2 = GetEnvironmentVariableW(L"USERPROFILE", docs, MAX_PATH);
        if (n2 == 0 || n2 >= MAX_PATH - 12) return false;
        wcscat_s(docs, L"\\Documents");
    }
    return Narrow(docs, out, cap);
}

namespace {
std::wstring FromAcp(const char* s) {
    if (!s) return {};
    const int n = MultiByteToWideChar(CP_ACP, 0, s, -1, nullptr, 0);
    std::wstring w(n > 0 ? static_cast<size_t>(n) : 1, L'\0');
    if (n > 0) MultiByteToWideChar(CP_ACP, 0, s, -1, w.data(), n);
    w.resize(wcslen(w.c_str()));
    return w;
}
}  // namespace

#ifdef DDCOOP_DEV
namespace {
HRESULT (WINAPI* g_folder)(HWND, int, HANDLE, DWORD, LPWSTR) = nullptr;
HRESULT WINAPI FolderDetour(HWND w, int id, HANDLE t, DWORD f, LPWSTR out) {
    wchar_t test[MAX_PATH] = {};
    const DWORD n = GetEnvironmentVariableW(L"DD_TEST_DOCUMENTS", test, MAX_PATH);
    if ((id & 0xFF) == CSIDL_PERSONAL && n > 0 && n < MAX_PATH) {
        wcscpy_s(out, MAX_PATH, test);
        return S_OK;
    }
    return g_folder(w, id, t, f, out);
}
}  // namespace

void TestDocumentsForTheGame() {
    if (GetEnvironmentVariableW(L"DD_TEST_DOCUMENTS", nullptr, 0) == 0) return;
    g_folder = reinterpret_cast<decltype(g_folder)>(
        PatchExeIat("SHELL32.dll", "SHGetFolderPathW", reinterpret_cast<void*>(&FolderDetour)));
}
#endif

DWORD IniRead(const char* section, const char* key, const char* fallback, char* out, DWORD cap,
              const char* file) {
    if (!out || !cap) return 0;
    std::wstring v(cap, L'\0');
    GetPrivateProfileStringW(FromAcp(section).c_str(), FromAcp(key).c_str(),
                             FromAcp(fallback ? fallback : "").c_str(), v.data(), cap,
                             Wide(file).c_str());
    if (WideCharToMultiByte(CP_ACP, 0, v.c_str(), -1, out, static_cast<int>(cap), nullptr,
                            nullptr) <= 0) {
        out[cap - 1] = '\0';
    }
    return static_cast<DWORD>(strlen(out));
}

BOOL IniWrite(const char* section, const char* key, const char* value, const char* file) {
    return WritePrivateProfileStringW(FromAcp(section).c_str(), key ? FromAcp(key).c_str() : nullptr,
                                      value ? FromAcp(value).c_str() : nullptr, Wide(file).c_str());
}

UINT IniInt(const char* section, const char* key, INT fallback, const char* file) {
    return GetPrivateProfileIntW(FromAcp(section).c_str(), FromAcp(key).c_str(), fallback,
                                 Wide(file).c_str());
}

bool StartProgram(const wchar_t* exe, const wchar_t* command, const wchar_t* env, const wchar_t* dir,
                  DWORD* pid) {
    std::vector<wchar_t> cmd(command, command + wcslen(command) + 1);   // Windows may write to it
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe, cmd.data(), nullptr, nullptr, FALSE,
                        env ? CREATE_UNICODE_ENVIRONMENT : 0, const_cast<wchar_t*>(env), dir, &si, &pi)) {
        return false;
    }
    if (pid) *pid = pi.dwProcessId;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

}  // namespace ddc::u8
