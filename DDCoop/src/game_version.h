#pragma once

#include <cstddef>
#include <cstdint>

namespace ddc {

// WHICH DARKEST.EXE IS THIS?
//
// Every address the mod uses -- functions, globals, field offsets -- was found in
// one build of the game. A different build (a future patch, GOG, Epic, the
// Microsoft Store) moves them, and reading the wrong memory crashes the game or,
// worse, corrupts a save. So before anything else the mod fingerprints the
// running executable and, if it is not a build the mod was made for, does
// nothing but say so on screen.
//
// The fingerprint is read from the PE header already in memory (link time
// stamp + image size), so it costs nothing and is safe inside DllMain.
void CheckGameBuild();
bool GameBuildSupported();
uint32_t GameBuildStamp();
uint32_t GameBuildImageSize();
// "6A8F713B-02FAA000 (Steam)" or "6A8F713B-02FAA000 (unknown)".
void GameBuildText(char* out, size_t cap);

} // namespace ddc
