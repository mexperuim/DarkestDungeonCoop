// screenshot.cpp -- read back the frame the game just drew.
//
// WHY THIS EXISTS. Every UI change in this mod has been checked by asking the
// player to walk into a fight and describe what they saw. That is slow, and it
// is the reason the monster panel took a dozen rounds to place. A capture taken
// from outside the process cannot replace it: the two test installs sit on top
// of each other, and the window that is behind comes back black or comes back
// showing the other game. glReadPixels on the game's own back buffer does not
// care what is in front of the window, whether it has focus, or whether anyone
// is at the machine.
//
// It runs on the render thread, inside the swap hook, which is the only place
// the GL context is current. That costs a few milliseconds on the frame it
// fires and nothing at all on every other frame -- the trigger is a file
// existence check, throttled to four times a second.
//
// NO IMAGE ENCODER IS LINKED. The mod writes the pixels out raw and
// tools\shot.py encodes the PNG with Python's own zlib. A PNG writer inside the
// render thread of a game we are trying to keep stable is not worth the pixels.

#include "screenshot.h"

#include <windows.h>
#include <gl/GL.h>
#include <cstdio>
#include <cstring>
#include <vector>

#include "log.h"

namespace ddc {
namespace {

bool g_enabled = false;
char g_req[MAX_PATH]   = {};
char g_raw[MAX_PATH]   = {};
char g_ready[MAX_PATH] = {};
DWORD g_last_poll = 0;
unsigned long g_taken = 0;

void PathBesideExe(const char* leaf, char* out, size_t n) {
    char path[MAX_PATH];
    GetModuleFileNameA(nullptr, path, MAX_PATH);
    char* slash = strrchr(path, '\\');
    if (slash) slash[1] = '\0';
    strncpy_s(out, n, path, _TRUNCATE);
    strncat_s(out, n, leaf, _TRUNCATE);
}

bool Exists(const char* path) {
    return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES;
}

// Whole file in one write, then the marker. A reader that sees ddcoop-shot.ready
// is guaranteed a complete ddcoop-shot.raw behind it -- polling the raw file
// itself would hand out half a picture.
bool WriteRaw(const unsigned char* pixels, int w, int h) {
    HANDLE f = CreateFileA(g_raw, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;

    unsigned char head[16] = {};
    memcpy(head, "DDSHOT01", 8);
    const unsigned uw = static_cast<unsigned>(w), uh = static_cast<unsigned>(h);
    memcpy(head + 8, &uw, 4);
    memcpy(head + 12, &uh, 4);

    DWORD wrote = 0;
    bool ok = WriteFile(f, head, sizeof(head), &wrote, nullptr) != 0 && wrote == sizeof(head);

    // In chunks: WriteFile takes a DWORD, and a 4K frame is 33 MB.
    const size_t total = static_cast<size_t>(w) * static_cast<size_t>(h) * 4u;
    size_t done = 0;
    while (ok && done < total) {
        const DWORD chunk = static_cast<DWORD>((total - done) > (8u << 20) ? (8u << 20)
                                                                           : (total - done));
        ok = WriteFile(f, pixels + done, chunk, &wrote, nullptr) != 0 && wrote == chunk;
        done += wrote;
    }
    CloseHandle(f);
    return ok;
}

} // namespace

void InstallScreenshot(int enabled) {
    g_enabled = (enabled != 0);
    if (!g_enabled) return;
    PathBesideExe("ddcoop-shot.req", g_req, sizeof(g_req));
    PathBesideExe("ddcoop-shot.raw", g_raw, sizeof(g_raw));
    PathBesideExe("ddcoop-shot.ready", g_ready, sizeof(g_ready));
    // Anything left behind by a killed session would be answered instantly and
    // look like a fresh capture.
    DeleteFileA(g_req);
    DeleteFileA(g_ready);
    Logf("screenshot ON  write %s to ask for one; %s appears when it is taken",
         g_req, g_ready);
}

void CaptureIfRequested(int width, int height) {
    if (!g_enabled || width <= 0 || height <= 0) return;

    const DWORD now = GetTickCount();
    if (now - g_last_poll < 250) return;
    g_last_poll = now;
    if (!Exists(g_req)) return;

    // Taken first, so a failure cannot leave the request to fire on every poll
    // for the rest of the session.
    DeleteFileA(g_req);
    DeleteFileA(g_ready);

    std::vector<unsigned char> buf;
    const size_t bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    buf.resize(bytes);

    // READ WHAT IS BEING SHOWN, not what the game last read from.
    //
    // In the dungeon the game renders into an offscreen framebuffer and blits it
    // to the window, which leaves that offscreen buffer bound for READING while
    // the window is bound for drawing. The overlay draws into the window; a plain
    // glReadPixels read the offscreen copy. Result: every raid screenshot showed
    // the game with none of the mod's panels on it -- the front end, which has
    // no offscreen pass, showed them fine -- and the monster UI looked absent
    // when it was only absent from the picture.
    using BindFn = void (APIENTRY*)(GLenum target, GLuint framebuffer);
    static BindFn bind = reinterpret_cast<BindFn>(wglGetProcAddress("glBindFramebuffer"));
    constexpr GLenum kReadFramebuffer = 0x8CA8;          // GL_READ_FRAMEBUFFER
    constexpr GLenum kReadFramebufferBinding = 0x8CAA;   // GL_READ_FRAMEBUFFER_BINDING
    constexpr GLenum kDrawFramebufferBinding = 0x8CA6;   // GL_DRAW_FRAMEBUFFER_BINDING
    GLint read_fb = 0, draw_fb = 0, read_buffer = 0;
    glGetIntegerv(kReadFramebufferBinding, &read_fb);
    glGetIntegerv(kDrawFramebufferBinding, &draw_fb);
    glGetIntegerv(GL_READ_BUFFER, &read_buffer);
    const bool rebind = bind && read_fb != draw_fb;
    if (rebind) bind(kReadFramebuffer, static_cast<GLuint>(draw_fb));
    if (draw_fb == 0) glReadBuffer(GL_BACK);
    glGetError();                                        // clear anything stale

    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, buf.data());
    const GLenum err = glGetError();

    if (draw_fb == 0) glReadBuffer(static_cast<GLenum>(read_buffer));
    if (rebind) bind(kReadFramebuffer, static_cast<GLuint>(read_fb));
    static bool said = false;
    if (!said && rebind) {
        said = true;
        Logf("screenshot: the game had framebuffer %d bound for reading and %d for "
             "drawing -- reading the one on screen", read_fb, draw_fb);
    }
    if (err != GL_NO_ERROR) {
        Logf("screenshot: the frame could not be read back (GL error 0x%X)",
             static_cast<unsigned>(err));
        return;
    }

    // GL hands back bottom-up; everything that reads an image expects top-down.
    const size_t stride = static_cast<size_t>(width) * 4u;
    std::vector<unsigned char> row(stride);
    for (int y = 0; y < height / 2; ++y) {
        unsigned char* a = buf.data() + static_cast<size_t>(y) * stride;
        unsigned char* b = buf.data() + static_cast<size_t>(height - 1 - y) * stride;
        memcpy(row.data(), a, stride);
        memcpy(a, b, stride);
        memcpy(b, row.data(), stride);
    }

    if (!WriteRaw(buf.data(), width, height)) {
        Logf("screenshot: could not write %s", g_raw);
        return;
    }
    HANDLE marker = CreateFileA(g_ready, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                FILE_ATTRIBUTE_NORMAL, nullptr);
    if (marker != INVALID_HANDLE_VALUE) CloseHandle(marker);

    ++g_taken;
    Logf("screenshot: took picture %lu (%dx%d)", g_taken, width, height);
}

} // namespace ddc
