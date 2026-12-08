// art.cpp -- the game's own images, loaded for the guest's monster panel.
//
// The panel should look like Darkest Dungeon rather than like a debug overlay,
// and everything it needs already ships with the game:
//
//     shared/character/characterpanel_bg.png       the panel chrome
//     shared/character/characterpanel_frames.png   the slot frames
//     monsters/<id>/anim/<id>.sprite.combat.png    the creature itself
//     heroes/<class>/<class>.ability.one.png       skill icons
//
// The creature sheets come with Spine .atlas files naming every region and its
// exact rectangle (torso, tusks, drum, left_arm...), so a portrait is a NAMED
// CROP rather than a guessed one.
//
// MISSING ART IS NORMAL, NOT AN ERROR. A modded monster may have no sheet we can
// find, and a skill has no icon of its own at all. Every load returns a texture
// or nothing, callers draw a placeholder when it is nothing, and the log says
// what was missing once. A panel that refuses to draw because one PNG was absent
// would be worse than one drawn with a plain box in its place.
//
// Textures are cached by path and never freed: a dungeon has a handful of
// creature kinds, the sheets are small, and freeing GL objects from the wrong
// thread is a real way to crash a game.

#include "art.h"

#include <windows.h>
#include <gl/GL.h>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "../../third_party/stb_image.h"

#include "log.h"

#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

namespace ddc {
namespace {

std::map<std::string, Texture> g_cache;
char g_root[MAX_PATH] = {};
bool g_ready = false;

// Read a whole file. Returns empty on anything at all going wrong -- a missing
// file is the expected case here, not an exception.
bool ReadFile(const char* path, std::string* out) {
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size) || size.QuadPart <= 0 || size.QuadPart > (64 << 20)) {
        CloseHandle(h);
        return false;
    }
    out->resize(static_cast<size_t>(size.QuadPart));
    DWORD got = 0;
    const BOOL ok = ::ReadFile(h, &(*out)[0], static_cast<DWORD>(out->size()), &got, nullptr);
    CloseHandle(h);
    if (!ok || got != out->size()) return false;
    return true;
}

} // namespace

void InstallArt(const char* game_root) {
    strncpy_s(g_root, sizeof(g_root), game_root ? game_root : "", _TRUNCATE);
    g_ready = g_root[0] != 0;
    Logf("art: %s (game files at \"%s\")",
         g_ready ? "ON -- the panel uses the game's own images" : "OFF, no game root",
         g_root);
}

const char* ArtRoot() { return g_root; }

Texture LoadTexture(const char* relative_path) {
    if (!g_ready || !relative_path || !relative_path[0]) return Texture{};

    auto it = g_cache.find(relative_path);
    if (it != g_cache.end()) return it->second;

    char full[MAX_PATH];
    snprintf(full, sizeof(full), "%s\\%s", g_root, relative_path);

    Texture tex{};
    std::string bytes;
    if (!ReadFile(full, &bytes)) {
        // Cached as a miss so a missing file is looked for once, not every frame.
        g_cache[relative_path] = tex;
        Logf("art: no file \"%s\" -- drawing a placeholder instead", relative_path);
        return tex;
    }

    int w = 0, h = 0, comp = 0;
    unsigned char* pixels = stbi_load_from_memory(
        reinterpret_cast<const unsigned char*>(bytes.data()),
        static_cast<int>(bytes.size()), &w, &h, &comp, 4);
    if (!pixels || w <= 0 || h <= 0) {
        if (pixels) stbi_image_free(pixels);
        g_cache[relative_path] = tex;
        Logf("art: \"%s\" could not be decoded -- drawing a placeholder instead",
             relative_path);
        return tex;
    }

    // THE UPLOAD STATE IS THE GAME'S, so set it for this call and put it back.
    //
    // A guest crashed inside the AMD driver (atio6axx.dll) reading ~190 KB past the
    // end of a sprite sheet's pixels, the moment the monster panel loaded its art
    // mid-fight. glTexImage2D honours whatever unpack state is current -- row
    // length, skipped rows and pixels, alignment, and a bound pixel-unpack buffer
    // (which turns our pointer into an offset) -- and the game leaves its own set
    // while it renders a battle. Loading the same file at a quieter moment had
    // worked, which is why it looked like the file's fault.
    using BindBufferFn = void (APIENTRY*)(GLenum target, GLuint buffer);
    static BindBufferFn bind_buffer =
        reinterpret_cast<BindBufferFn>(wglGetProcAddress("glBindBuffer"));
    constexpr GLenum kPixelUnpackBuffer = 0x88EC;          // GL_PIXEL_UNPACK_BUFFER
    constexpr GLenum kPixelUnpackBufferBinding = 0x88EF;   // ..._BINDING
    GLint was_pbo = 0, was_align = 4, was_row = 0, was_rows = 0, was_pixels = 0, was_tex = 0;
    glGetIntegerv(kPixelUnpackBufferBinding, &was_pbo);
    glGetIntegerv(GL_UNPACK_ALIGNMENT, &was_align);
    glGetIntegerv(GL_UNPACK_ROW_LENGTH, &was_row);
    glGetIntegerv(GL_UNPACK_SKIP_ROWS, &was_rows);
    glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &was_pixels);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &was_tex);
    if (was_pbo && bind_buffer) bind_buffer(kPixelUnpackBuffer, 0);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);

    GLuint id = 0;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    stbi_image_free(pixels);

    glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(was_tex));
    glPixelStorei(GL_UNPACK_ALIGNMENT, was_align);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, was_row);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, was_rows);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, was_pixels);
    if (was_pbo && bind_buffer) bind_buffer(kPixelUnpackBuffer, static_cast<GLuint>(was_pbo));
    if (was_pbo || was_row || was_rows || was_pixels) {
        Logf("art: the game had unpack state set (buffer %d, row length %d, skip %d/%d) "
             "-- cleared for this upload and restored", was_pbo, was_row, was_rows, was_pixels);
    }

    tex.id = static_cast<unsigned>(id);
    tex.w = w;
    tex.h = h;
    g_cache[relative_path] = tex;
    Logf("art: loaded \"%s\" (%dx%d)", relative_path, w, h);
    return tex;
}

bool LoadAtlasRegion(const char* atlas_relative, const char* region, AtlasRegion* out) {
    if (!g_ready || !atlas_relative || !region || !out) return false;
    char full[MAX_PATH];
    snprintf(full, sizeof(full), "%s\\%s", g_root, atlas_relative);
    std::string text;
    if (!ReadFile(full, &text)) return false;

    // A Spine atlas is plain text: a region name at column 0, then indented
    // "key: value" lines. Only xy and size are needed to crop.
    //
    //     torso
    //       rotate: false
    //       xy: 1050, 98
    //       size: 153, 266
    const std::string want = region;
    size_t i = 0;
    bool in_region = false;
    while (i < text.size()) {
        size_t eol = text.find('\n', i);
        if (eol == std::string::npos) eol = text.size();
        std::string line = text.substr(i, eol - i);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        const bool indented = !line.empty() && (line[0] == ' ' || line[0] == '\t');
        if (!indented) {
            in_region = (line == want);
        } else if (in_region) {
            const char* p = line.c_str();
            while (*p == ' ' || *p == '\t') ++p;
            int a = 0, b = 0;
            if (sscanf_s(p, "xy: %d, %d", &a, &b) == 2) {
                out->x = a;
                out->y = b;
            } else if (sscanf_s(p, "size: %d, %d", &a, &b) == 2) {
                out->w = a;
                out->h = b;
                return out->w > 0 && out->h > 0;   // xy always precedes size
            } else if (sscanf_s(p, "rotate: %d", &a) == 1) {
                out->rotated = (a != 0);
            } else if (strncmp(p, "rotate: true", 12) == 0) {
                out->rotated = true;
            }
        }
        i = eol + 1;
    }
    return false;
}

} // namespace ddc
