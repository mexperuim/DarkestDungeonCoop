// update_check.cpp -- see update_check.h.

#include "update_check.h"

#include <windows.h>
#include <winhttp.h>
#include <shellapi.h>
#include <cstdio>
#include <cstring>
#include <string>

#include "log.h"
#include "version.h"

#pragma comment(lib, "winhttp.lib")

namespace ddc {
namespace {

constexpr wchar_t kHost[] = L"api.github.com";
constexpr wchar_t kPath[] = L"/repos/mexperuim/DarkestDungeonCoop/releases/latest";
constexpr char kDownloadPage[] = "https://www.nexusmods.com/darkestdungeon/mods/2282";

volatile LONG g_found = 0;      // 1 once g_newer holds a newer version
char g_newer[24] = {};

// "1.2.3" or "v1.2.3" -> {1,2,3}; false when it is not three numbers.
bool ParseVersion(const char* s, int v[3]) {
    if (*s == 'v' || *s == 'V') ++s;
    return sscanf_s(s, "%d.%d.%d", &v[0], &v[1], &v[2]) == 3;
}

bool Newer(const int a[3], const int b[3]) {
    for (int i = 0; i < 3; ++i) {
        if (a[i] != b[i]) return a[i] > b[i];
    }
    return false;
}

std::string Fetch() {
    std::string body;
    HINTERNET s = WinHttpOpen(L"DDCoop-update-check", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) return body;
    WinHttpSetTimeouts(s, 5000, 5000, 5000, 5000);
    HINTERNET c = WinHttpConnect(s, kHost, INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", kPath, nullptr, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                    : nullptr;
    if (r && WinHttpSendRequest(r, L"Accept: application/vnd.github+json\r\n", (DWORD)-1L,
                                WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(r, nullptr)) {
        DWORD status = 0, len = sizeof(status);
        WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &len, WINHTTP_NO_HEADER_INDEX);
        if (status == 200) {
            char buf[4096];
            DWORD got = 0;
            while (body.size() < 256 * 1024 && WinHttpReadData(r, buf, sizeof(buf), &got) && got) {
                body.append(buf, got);
            }
        }
    }
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    WinHttpCloseHandle(s);
    return body;
}

DWORD WINAPI CheckThread(LPVOID) {
    const std::string body = Fetch();
    const size_t at = body.find("\"tag_name\"");
    if (at == std::string::npos) {
        Logf("update check: no answer from GitHub -- nothing shown");
        return 0;
    }
    const size_t q1 = body.find('"', body.find(':', at) + 1);
    const size_t q2 = q1 == std::string::npos ? q1 : body.find('"', q1 + 1);
    if (q2 == std::string::npos || q2 - q1 > 20) return 0;
    const std::string tag = body.substr(q1 + 1, q2 - q1 - 1);
    int latest[3] = {}, mine[3] = {};
    if (!ParseVersion(tag.c_str(), latest) || !ParseVersion(DDCOOP_VERSION, mine)) return 0;
    if (Newer(latest, mine)) {
        sprintf_s(g_newer, "%d.%d.%d", latest[0], latest[1], latest[2]);
        InterlockedExchange(&g_found, 1);
        Logf("update check: DD Co-op %s is out (this is %s) -- the panel offers the download",
             g_newer, DDCOOP_VERSION);
    } else {
        Logf("update check: no release newer than %s (latest on GitHub: %s)", DDCOOP_VERSION, tag.c_str());
    }
    return 0;
}

}  // namespace

void StartUpdateCheck(const char* ini) {
    if (ini && ini[0] && GetPrivateProfileIntA("ui", "update_check", 1, ini) == 0) {
        Logf("update check: off ([ui] update_check=0)");
        return;
    }
    HANDLE t = CreateThread(nullptr, 0, &CheckThread, nullptr, 0, nullptr);
    if (t) CloseHandle(t);
}

bool NewerVersionOut(char* ver, size_t n) {
    if (InterlockedCompareExchange(&g_found, 0, 0) == 0) return false;
    if (ver && n) strncpy_s(ver, n, g_newer, _TRUNCATE);
    return true;
}

void OpenDownloadPage() {
    ShellExecuteA(nullptr, "open", kDownloadPage, nullptr, nullptr, SW_SHOWNORMAL);
}

}  // namespace ddc
