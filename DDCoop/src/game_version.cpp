// game_version.cpp -- refuse to run on a Darkest.exe the mod was not made for.

#include "game_version.h"
#include "ini_gate.h"

#include <windows.h>
#include <cstdio>
#include <cstdlib>

namespace ddc {
namespace {

struct KnownBuild {
    uint32_t stamp;       // IMAGE_FILE_HEADER::TimeDateStamp
    uint32_t image_size;  // IMAGE_OPTIONAL_HEADER::SizeOfImage
    const char* name;
};

// Add a row only after the whole mod has been re-mapped and tested on that
// build: matching here is what switches every offset-based hook on.
constexpr KnownBuild kKnown[] = {
    // Steam build of 2026-11-06. Code remapped by tools\port_bytes.py against the
    // 2026-09-23 build (0x6AB13309, source copy research\src_build_6AB13309); this update
    // also grew engine structs: actor fields from ~0xD3C up moved (+0x70 for everything
    // the mod reads), skill records +8 (strides 0x500 / 0x510). See toolsield_shift.py.
    {0x6AE4C882u, 0x02FC1000u, "Steam"},
};

bool g_checked = false;
bool g_supported = false;
uint32_t g_stamp = 0;
uint32_t g_image = 0;
const char* g_name = "unknown";

} // namespace

void CheckGameBuild() {
    if (g_checked) return;
    g_checked = true;
    const auto* base = reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
    if (!base) return;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;
    g_stamp = nt->FileHeader.TimeDateStamp;
    g_image = nt->OptionalHeader.SizeOfImage;

    // Developer test only: pretend this is an unknown build, to exercise the
    // refusal path without a second copy of the game.
    char fake[8] = {};
    const bool pretend = DdcDevBuild() &&
                         GetEnvironmentVariableA("DD_COOP_TEST_UNKNOWN_BUILD", fake,
                                                 sizeof(fake)) && fake[0] == '1';
    if (pretend) return;

#ifdef DDCOOP_DEV
    // Developer builds only: tools\update_game.py tries the mod on a new version before it
    // is accepted (the variable names the one version meant).
    char trying[16] = {};
    if (GetEnvironmentVariableA("DD_COOP_TRY_BUILD", trying, sizeof(trying)) &&
        strtoul(trying, nullptr, 16) == g_stamp && g_stamp) {
        g_supported = true;
        g_name = "being tried";
        return;
    }
#endif

    for (const KnownBuild& k : kKnown) {
        if (k.stamp == g_stamp && k.image_size == g_image) {
            g_supported = true;
            g_name = k.name;
            return;
        }
    }
}

bool GameBuildSupported() { return g_supported; }
uint32_t GameBuildStamp() { return g_stamp; }
uint32_t GameBuildImageSize() { return g_image; }

void GameBuildText(char* out, size_t cap) {
    sprintf_s(out, cap, "%08X-%08X (%s)", g_stamp, g_image, g_name);
}

} // namespace ddc
