#pragma once
#include <cstddef>

namespace ddc {

// IS A NEWER VERSION OUT? (2026-12-29:
// "everyone needs the same version, so this should cut down on mismatches").
// Once per game start, in the background: the tag of the mod's latest GitHub
// Release (api.github.com, no account, nothing about the player sent). Newer
// than this build -> the panel shows a button to the mod's Nexus page.
// [ui] update_check=0 turns it off.
void StartUpdateCheck(const char* ini);

// True once the check has found a newer version; *ver gets it ("1.2.3").
bool NewerVersionOut(char* ver, size_t n);

// Opens the mod's download page in the player's browser.
void OpenDownloadPage();

}  // namespace ddc
