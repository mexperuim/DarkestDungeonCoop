#pragma once

namespace ddc {

// The game's own images, for the guest's monster panel.
//
// The panel should look like Darkest Dungeon, and the game already ships the
// chrome (shared/character/characterpanel_bg.png), the creatures (monster sprite
// sheets) and the skill icons (hero ability art). This loads them.
//
// MISSING ART IS EXPECTED. Modded creatures may have no sheet we can find, and
// monsters have no skill icons of their own at all, so every load may return
// nothing and callers draw a placeholder. That is a permanent fallback, not
// scaffolding: a creature we have no picture of must still be playable.
struct Texture {
    unsigned id = 0;   // GL texture name, 0 when there is no image
    int w = 0;
    int h = 0;
    bool ok() const { return id != 0 && w > 0 && h > 0; }
};

// One named rectangle inside a Spine atlas, e.g. "torso" or "tusks". Lets a
// portrait be cropped from a named region rather than a guessed rectangle.
struct AtlasRegion {
    int x = 0, y = 0, w = 0, h = 0;
    bool rotated = false;   // Spine packs some regions turned 90 degrees
};

void InstallArt(const char* game_root);
const char* ArtRoot();

// Path is relative to the game folder, with backslashes. Cached, including
// misses, so a missing file is looked for once rather than every frame.
Texture LoadTexture(const char* relative_path);

// Parse one region out of a Spine .atlas. False if the file or region is absent.
bool LoadAtlasRegion(const char* atlas_relative, const char* region, AtlasRegion* out);

} // namespace ddc
