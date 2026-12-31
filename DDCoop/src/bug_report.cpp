// bug_report.cpp -- "Save a bug report": the logs a player needs to send, in
// one zip, with what identifies them masked. See bug_report.h.
//
// A plain stored zip (no compression): a few dozen lines, no library, and every
// Windows version opens it. Logs are small text; size does not matter here.

#include "bug_report.h"

#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "game_version.h"
#include "log.h"
#include "mod_check.h"
#include "net.h"
#include "seats.h"
#include "shared_log.h"
#include "version.h"

namespace ddc {
namespace {

// The end of a log is where the trouble is; a verbose log can run to hundreds
// of megabytes.
constexpr size_t kMaxFileBytes = 16u * 1024u * 1024u;

uint32_t Crc32(const std::string& s) {
    static uint32_t table[256];
    static bool ready = false;
    if (!ready) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        ready = true;
    }
    uint32_t c = 0xFFFFFFFFu;
    for (unsigned char b : s) c = table[(c ^ b) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

// Read a file the game may still be writing (the log is open for append).
bool ReadShared(const char* path, std::string* out) {
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    GetFileSizeEx(h, &size);
    uint64_t want = static_cast<uint64_t>(size.QuadPart);
    std::string head;
    if (want > kMaxFileBytes) {
        LARGE_INTEGER at{};
        at.QuadPart = static_cast<LONGLONG>(want - kMaxFileBytes);
        SetFilePointerEx(h, at, nullptr, FILE_BEGIN);
        head = "[bug report: only the last 16 MB of this file are included]\n";
        want = kMaxFileBytes;
    }
    out->assign(static_cast<size_t>(want), '\0');
    DWORD got = 0;
    const BOOL ok = want == 0 || ReadFile(h, &(*out)[0], static_cast<DWORD>(want), &got, nullptr);
    CloseHandle(h);
    if (!ok) return false;
    out->resize(got);
    out->insert(0, head);
    return true;
}

bool IsDigit(char c) { return c >= '0' && c <= '9'; }

// a.b.c.d -> <ip>, except the loopback address, which says nothing about anyone.
void MaskIps(std::string* s) {
    std::string r;
    r.reserve(s->size());
    size_t i = 0;
    const size_t n = s->size();
    while (i < n) {
        if (IsDigit((*s)[i]) && (i == 0 || (!IsDigit((*s)[i - 1]) && (*s)[i - 1] != '.'))) {
            size_t j = i;
            int parts = 0;
            for (;;) {
                const size_t start = j;
                int value = 0;
                while (j < n && IsDigit((*s)[j]) && j - start < 3) value = value * 10 + ((*s)[j++] - '0');
                if (j == start || value > 255) break;
                ++parts;
                if (parts == 4 || j >= n || (*s)[j] != '.' || j + 1 >= n || !IsDigit((*s)[j + 1])) break;
                ++j;
            }
            if (parts == 4 && (j >= n || !IsDigit((*s)[j]))) {
                const std::string ip = s->substr(i, j - i);
                r += (ip == "127.0.0.1") ? ip : "<ip>";
                i = j;
                continue;
            }
        }
        r += (*s)[i++];
    }
    s->swap(r);
}

bool IsHex(char c) { return IsDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

char Lower(char c) { return (c >= 'A' && c <= 'Z') ? char(c - 'A' + 'a') : c; }
bool WordChar(char c) { return IsDigit(c) || (Lower(c) >= 'a' && Lower(c) <= 'z') || c == '_'; }

// IPv6 (Tailscale hands these out): a run of hex digits and colons with at least
// three colons. Clock times ("12:34:56.789") have two, so they are left alone.
void MaskIpv6(std::string* s) {
    std::string r;
    r.reserve(s->size());
    size_t i = 0;
    const size_t n = s->size();
    while (i < n) {
        const char c = (*s)[i];
        if ((IsHex(c) || c == ':') && (i == 0 || !(IsHex((*s)[i - 1]) || (*s)[i - 1] == ':'))) {
            size_t j = i;
            int colons = 0;
            while (j < n && (IsHex((*s)[j]) || (*s)[j] == ':')) colons += (*s)[j++] == ':';
            // "fe80::1": a short form has "::" between two colons' worth of digits. Not
            // C++ names in the log ("Raid::Move"): those touch other letters, or hold no digit.
            bool digit = false;
            for (size_t k = i; k < j; ++k) digit = digit || IsDigit((*s)[k]);
            const bool alone = (i == 0 || !WordChar((*s)[i - 1])) && (j >= n || !WordChar((*s)[j]));
            const size_t dbl = s->find("::", i);
            if (colons >= 3 || (digit && alone && dbl != std::string::npos && dbl < j)) {
                r += "<ip>";
                i = j;
                continue;
            }
            r.append(*s, i, j - i);
            i = j;
            continue;
        }
        r += c;
        ++i;
    }
    s->swap(r);
}

// Every occurrence of `from`, ignoring case, that is a whole word (or a whole
// path, when `from` is one).
void ReplaceWord(std::string* s, const std::string& from, const char* to) {
    if (from.size() < 2) return;
    std::string r;
    r.reserve(s->size());
    const size_t n = s->size(), m = from.size();
    size_t i = 0;
    while (i < n) {
        bool hit = i + m <= n && (i == 0 || !WordChar((*s)[i - 1])) &&
                   (i + m == n || !WordChar((*s)[i + m]));
        for (size_t k = 0; hit && k < m; ++k) hit = Lower((*s)[i + k]) == Lower(from[k]);
        if (hit) {
            r += to;
            i += m;
        } else {
            r += (*s)[i++];
        }
    }
    s->swap(r);
}

// Steam account ids (17 digits from 7656119) and e-mail addresses.
void MaskAccounts(std::string* s) {
    std::string r;
    r.reserve(s->size());
    const size_t n = s->size();
    size_t i = 0;
    while (i < n) {
        if (i + 17 <= n && s->compare(i, 7, "7656119") == 0 && (i == 0 || !IsDigit((*s)[i - 1]))) {
            size_t j = i;
            while (j < n && IsDigit((*s)[j])) ++j;
            if (j - i == 17) {
                r += "<steam id>";
                i = j;
                continue;
            }
        }
        if ((*s)[i] == '@' && i > 0 && WordChar((*s)[i - 1])) {
            size_t a = r.size();
            while (a > 0 && (WordChar(r[a - 1]) || r[a - 1] == '.' || r[a - 1] == '-' || r[a - 1] == '+')) --a;
            size_t j = i + 1;
            while (j < n && (WordChar((*s)[j]) || (*s)[j] == '.' || (*s)[j] == '-')) ++j;
            if (s->find('.', i) < j) {
                r.resize(a);
                r += "<e-mail>";
                i = j;
                continue;
            }
        }
        r += (*s)[i++];
    }
    s->swap(r);
}

#ifdef DDCOOP_DEV
// DEVELOPER TEST ([diag] test_shared_log): a person and a PC with names this one has not.
const wchar_t kTestHome[] = L"C:\\Users\\Zo\u00EB M\u00FCller-\u010Capek";
const wchar_t kTestPc[] = L"B\u00DCRO PC";
bool g_test_names = false;
#endif

// What identifies the player: addresses, the Windows account and PC, the
// configured host, Steam ids, e-mail. Run on every file that goes in.

// Every way a name can stand in a log: the Windows code page and UTF-8 (the game writes
// both), and in other upper/lower case -- ReplaceWord folds only plain letters.
void ReplaceName(std::string* s, const wchar_t* name, const char* to) {
    if (!name || !name[0]) return;
    wchar_t form[3][MAX_PATH] = {};
    for (auto& f : form) wcsncpy_s(f, name, _TRUNCATE);
    CharLowerW(form[1]);
    CharUpperW(form[2]);
    for (const auto& f : form) {
        for (const UINT cp : {static_cast<UINT>(CP_UTF8), static_cast<UINT>(CP_ACP)}) {
            char b[MAX_PATH * 4] = {};
            if (WideCharToMultiByte(cp, 0, f, -1, b, sizeof(b), nullptr, nullptr) > 0) ReplaceWord(s, b, to);
        }
    }
}

// A folder: as it is, with forward slashes, and in its short form ("JOHNDO~1").
void ReplaceFolder(std::string* s, const wchar_t* dir, const char* to, const char* leaf_to) {
    if (!dir || wcslen(dir) < 4) return;          // never a bare drive
    wchar_t shortened[MAX_PATH] = {};
    GetShortPathNameW(dir, shortened, MAX_PATH);
    for (const wchar_t* d : {dir, static_cast<const wchar_t*>(shortened)}) {
        if (!d[0]) continue;
        wchar_t fwd[MAX_PATH] = {};
        wcsncpy_s(fwd, d, _TRUNCATE);
        for (wchar_t& c : fwd) if (c == L'\\') c = L'/';
        ReplaceName(s, d, to);
        ReplaceName(s, fwd, to);
        const wchar_t* leaf = wcsrchr(d, L'\\');
        if (leaf_to && leaf && leaf[1]) ReplaceName(s, leaf + 1, leaf_to);
    }
}

void Mask(std::string* s) {
    // Documents first: moved elsewhere (OneDrive, another drive) its path can name a
    // company or a person the home folder does not.
    wchar_t docs[MAX_PATH] = {}, profile[MAX_PATH] = {}, user[256] = {}, pc[MAX_COMPUTERNAME_LENGTH + 1] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, docs))) {
        ReplaceFolder(s, docs, "<documents>", nullptr);
    }
    if (GetEnvironmentVariableW(L"USERPROFILE", profile, MAX_PATH)) ReplaceFolder(s, profile, "<home>", "<user>");
    DWORD n = 256;
    if (GetUserNameW(user, &n)) ReplaceName(s, user, "<user>");
    n = MAX_COMPUTERNAME_LENGTH + 1;
    if (GetComputerNameW(pc, &n)) ReplaceName(s, pc, "<pc>");
#ifdef DDCOOP_DEV
    if (g_test_names) {
        ReplaceFolder(s, kTestHome, "<home>", "<user>");
        ReplaceName(s, kTestPc, "<pc>");
    }
#endif
    // The host the player typed may be a name rather than a number.
    char exe[MAX_PATH], ini[MAX_PATH], host[256] = {};
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    char* slash = strrchr(exe, '\\');
    if (slash) slash[1] = '\0';
    sprintf_s(ini, "%sddcoop.ini", exe);
    GetPrivateProfileStringA("net", "host_ip", "", host, sizeof(host), ini);
    if (host[0] && strcmp(host, "127.0.0.1") != 0 && _stricmp(host, "localhost") != 0) {
        ReplaceWord(s, host, "<ip>");
    }
    // The session password never leaves the PC, not even in a bug report.
    char pw[64] = {};
    GetPrivateProfileStringA("net", "password", "", pw, sizeof(pw), ini);
    if (pw[0]) ReplaceWord(s, pw, "<password>");
    // Nor the Steam invite code (this version's and the older ones'): it lets a friend
    // in as the password does.
    for (const char* key : {"invite_code", "steam_invite_code"}) {
        GetPrivateProfileStringA("net", key, "", pw, sizeof(pw), ini);
        if (pw[0]) ReplaceWord(s, pw, "<invite code>");
    }
    // Nor what tells a host that this player is the same one as before.
    GetPrivateProfileStringA("net", "player_key", "", pw, sizeof(pw), ini);
    if (pw[0]) ReplaceWord(s, pw, "<player key>");
    SecureZeroMemory(pw, sizeof(pw));
    MaskIps(s);
    MaskIpv6(s);
    MaskAccounts(s);
}

struct Entry {
    std::string name;
    std::string data;
    uint32_t crc = 0;
    uint32_t offset = 0;
};

void Put16(std::string* o, uint16_t v) { o->push_back(char(v & 0xFF)); o->push_back(char(v >> 8)); }
void Put32(std::string* o, uint32_t v) { Put16(o, uint16_t(v & 0xFFFF)); Put16(o, uint16_t(v >> 16)); }

bool WriteZip(const char* path, std::vector<Entry>& files) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    const uint16_t dos_time = uint16_t((st.wHour << 11) | (st.wMinute << 5) | (st.wSecond / 2));
    const uint16_t dos_date = uint16_t(((st.wYear - 1980) << 9) | (st.wMonth << 5) | st.wDay);
    std::string z;
    for (Entry& e : files) {
        e.crc = Crc32(e.data);
        e.offset = static_cast<uint32_t>(z.size());
        Put32(&z, 0x04034b50);
        Put16(&z, 10); Put16(&z, 0); Put16(&z, 0);          // version, flags, stored
        Put16(&z, dos_time); Put16(&z, dos_date);
        Put32(&z, e.crc);
        Put32(&z, uint32_t(e.data.size())); Put32(&z, uint32_t(e.data.size()));
        Put16(&z, uint16_t(e.name.size())); Put16(&z, 0);
        z += e.name;
        z += e.data;
    }
    const uint32_t dir_at = static_cast<uint32_t>(z.size());
    for (const Entry& e : files) {
        Put32(&z, 0x02014b50);
        Put16(&z, 20); Put16(&z, 10); Put16(&z, 0); Put16(&z, 0);
        Put16(&z, dos_time); Put16(&z, dos_date);
        Put32(&z, e.crc);
        Put32(&z, uint32_t(e.data.size())); Put32(&z, uint32_t(e.data.size()));
        Put16(&z, uint16_t(e.name.size())); Put16(&z, 0); Put16(&z, 0);
        Put16(&z, 0); Put16(&z, 0); Put32(&z, 0);
        Put32(&z, e.offset);
        z += e.name;
    }
    const uint32_t dir_size = static_cast<uint32_t>(z.size()) - dir_at;
    Put32(&z, 0x06054b50);
    Put16(&z, 0); Put16(&z, 0);
    Put16(&z, uint16_t(files.size())); Put16(&z, uint16_t(files.size()));
    Put32(&z, dir_size); Put32(&z, dir_at);
    Put16(&z, 0);

    HANDLE h = CreateFileW(u8::Wide(path).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    const BOOL ok = WriteFile(h, z.data(), static_cast<DWORD>(z.size()), &wrote, nullptr);
    CloseHandle(h);
    return ok && wrote == z.size();
}

// Who has played here ([players]) and what the player calls themselves are nobody else's business.
void DropPlayers(std::string* s) {
    std::string out;
    bool players = false;
    for (size_t at = 0; at < s->size();) {
        size_t end = s->find('\n', at);
        end = end == std::string::npos ? s->size() : end + 1;
        const std::string line = s->substr(at, end - at);
        if (line[0] == '[') players = _strnicmp(line.c_str(), "[players]", 9) == 0;
        if (!players && _strnicmp(line.c_str(), "player_name", 11) != 0) out += line;
        at = end;
    }
    *s = out;
}

void AddFile(std::vector<Entry>* files, const char* dir, const char* leaf) {
    char path[MAX_PATH];
    sprintf_s(path, "%s%s", dir, leaf);
    Entry e;
    if (!ReadShared(path, &e.data)) return;
    if (!strcmp(leaf, "ddcoop.ini")) DropPlayers(&e.data);
    Mask(&e.data);
    e.name = leaf;
    files->push_back(std::move(e));
}

std::string Summary() {
    char line[512];
    std::string s = "Darkest Dungeon Together -- bug report\r\n\r\n";
    SYSTEMTIME st;
    GetLocalTime(&st);
    sprintf_s(line, "Saved: %04d-%02d-%02d %02d:%02d\r\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    s += line;
    sprintf_s(line, "Mod version: %s (protocol %u)\r\n", DDCOOP_VERSION, unsigned(kProtocolVersion));
    s += line;
    char build[128] = {};
    GameBuildText(build, sizeof(build));
    sprintf_s(line, "Game build: %s%s\r\n", build, GameBuildSupported() ? "" : " (NOT a build this mod knows)");
    s += line;
    const Role role = CurrentRole();
    sprintf_s(line, "This game: %s\r\n",
              role == Role::Host ? "host" : role == Role::Guest ? "guest" : "not in a co-op session");
    s += line;
    if (role == Role::Host) {
        for (uint8_t p = 1; p < kMaxPlayers; ++p) {
            if (!NetPlayerConnected(p)) continue;
            sprintf_s(line, "  %s connected, ping %d ms\r\n", PlayerName(p), NetPingMs(p));
            s += line;
        }
    } else if (role == Role::Guest) {
        sprintf_s(line, "  host %s, ping %d ms\r\n", NetPeerConnected() ? "connected" : "NOT connected",
                  NetPingMs(0));
        s += line;
    }
    static ModList mods;
    char save_dir[MAX_PATH] = {};
    if (CurrentSaveDir(save_dir, sizeof(save_dir)) && ReadRequiredMods(save_dir, &mods)) {
        sprintf_s(line, "Mods this campaign uses: %d\r\n", int(mods.count));
        s += line;
        for (int i = 0; i < mods.count && i < kMaxMods; ++i) {
            char title[kModNameLen] = {};
            ReadModTitle(mods.id[i], title, sizeof(title));
            sprintf_s(line, "  %s %s%s\r\n", mods.id[i], title, ModIsInstalled(mods.id[i]) ? "" : " (missing here)");
            s += line;
        }
    } else {
        s += "Mods: no campaign loaded\r\n";
    }
    s += "\r\nPlease also say what happened, roughly when, and what you were doing.\r\n";
    Mask(&s);
    return s;
}

} // namespace

bool SaveBugReport(char* out, size_t cap) {
    char exe_dir[MAX_PATH];
    GetModuleFileNameA(nullptr, exe_dir, MAX_PATH);
    char* slash = strrchr(exe_dir, '\\');
    if (slash) *(slash + 1) = 0;

    std::vector<Entry> files;
    Entry summary;
    summary.name = "summary.txt";
    summary.data = Summary();
    files.push_back(std::move(summary));
    // Every role's log: one install may run both sides, and the run before the
    // last relaunch (.prev) is often the one that went wrong.
    static const char* const kLeaves[] = {
        "ddcoop.log", "ddcoop.log.prev", "ddcoop-host.log", "ddcoop-host.log.prev",
        "ddcoop-guest.log", "ddcoop-guest.log.prev", "ddcoop.ini",
    };
    // NOT the game's app.log: it carries the player's PlayFab account id (tied to
    // their Steam account), and nothing it says is needed to read ours.
    for (const char* leaf : kLeaves) AddFile(&files, exe_dir, leaf);
    // The other players' logs, as their games sent them (shared_log.cpp).
    for (int host = 1; host >= 0; --host) {
        for (uint8_t p = 0; p < kMaxPlayers; ++p) {
            char leaf[64], prev[72];
            SharedLogLeaf(host != 0, p, leaf, sizeof(leaf));
            sprintf_s(prev, "%s.prev", leaf);
            AddFile(&files, exe_dir, leaf);
            AddFile(&files, exe_dir, prev);
        }
    }

    char docs[MAX_PATH] = {};
    if (!u8::DocumentsFolder(docs, sizeof(docs))) {
        sprintf_s(out, cap, "could not find the Documents folder");
        return false;
    }
    char dir[MAX_PATH];
    sprintf_s(dir, "%s\\Darkest\\DDCoop\\bug-reports", docs);
    SHCreateDirectoryExW(nullptr, u8::Wide(dir).c_str(), nullptr);
    SYSTEMTIME st;
    GetLocalTime(&st);
    char path[MAX_PATH];
    sprintf_s(path, "%s\\ddcoop-bug-report-%04d%02d%02d-%02d%02d%02d.zip", dir, st.wYear, st.wMonth,
              st.wDay, st.wHour, st.wMinute, st.wSecond);
    if (!WriteZip(path, files)) {
        sprintf_s(out, cap, "could not write %s", path);
        Logf("bug report: could not write %s", path);
        return false;
    }
    sprintf_s(out, cap, "%s", path);
    Logf("bug report: saved %s (%d files)", path, int(files.size()));
    return true;
}

void MaskPrivate(std::string* s) { Mask(s); }

#ifdef DDCOOP_DEV
std::string MaskTestLine() {
    g_test_names = true;
    std::string out;
    wchar_t lower[MAX_PATH] = {};
    wcscpy_s(lower, kTestHome);
    CharLowerW(lower);
    for (const UINT cp : {static_cast<UINT>(CP_UTF8), static_cast<UINT>(CP_ACP)}) {
        for (const wchar_t* w : {kTestHome, static_cast<const wchar_t*>(lower), kTestHome + 9, kTestPc}) {
            char b[MAX_PATH * 4] = {};
            WideCharToMultiByte(cp, 0, w, -1, b, sizeof(b), nullptr, nullptr);
            out += "[" + std::string(b) + "]";
        }
    }
    return out;
}
#endif

void ShowBugReport(const char* zip_path) {
    char args[MAX_PATH + 16];
    sprintf_s(args, "/select,\"%s\"", zip_path);
    ShellExecuteA(nullptr, "open", "explorer.exe", args, nullptr, SW_SHOWNORMAL);
}

} // namespace ddc
