#include "drag_watch.h"

#include <windows.h>

#include <cstdio>
#include <cstring>

#include "dd_offsets.h"
#include "MinHook.h"
#include "log.h"

namespace ddc {
using namespace off;   // dd_offsets.h
namespace {

// HeroDragObject::Render, 0x7CF060: the function whose assert reads
// "(drag_data != nullptr)" from hero_drag_object.cpp, "HeroDragObject::Render" --
// this build's own string, and the function the crash was in. It is reached through
// the drag object's vtable but is not in the six slots the RTTI dump lists, so it is
// hooked by address, its first bytes checked against this build.
constexpr unsigned char kPrologue[] = {0x48, 0x8B, 0xC4};

using RenderFn = void (*)(uintptr_t self, uintptr_t a, uintptr_t b, uintptr_t c);
RenderFn g_orig = nullptr;
volatile LONG g_frame = 0;        // DragWatchFrame, once per frame
volatile LONG g_drawn_in = -2;    // the frame a held hero was last drawn in
bool g_seen_one = false;

void RenderDetour(uintptr_t self, uintptr_t a, uintptr_t b, uintptr_t c) {
    g_drawn_in = g_frame;
    if (!g_seen_one) {
        g_seen_one = true;
        Logf("drag watch: a hero is held on the mouse (first one seen -- the watch works)");
    }
    g_orig(self, a, b, c);
}

}  // namespace

void InstallDragWatch(uintptr_t base) {
    void* fn = reinterpret_cast<void*>(base + kHeroDragRender);
    char got[3 * sizeof(kPrologue) + 1] = {};
    for (size_t i = 0; i < sizeof(kPrologue); ++i) {
        sprintf_s(got + i * 3, 4, "%02X ", static_cast<const unsigned char*>(fn)[i]);
    }
    if (memcmp(fn, kPrologue, sizeof(kPrologue)) != 0) {
        Logf("drag watch: HeroDragObject::Render is not where this build has it (starts %s) "
             "-- leaving a campaign does not wait for a held hero", got);
        return;
    }
    if (MH_CreateHook(fn, reinterpret_cast<void*>(&RenderDetour),
                      reinterpret_cast<void**>(&g_orig)) != MH_OK ||
        MH_EnableHook(fn) != MH_OK) {
        Logf("drag watch: could not hook HeroDragObject::Render");
        return;
    }
    Logf("drag watch ON  HeroDragObject::Render rva=0x%llX -- leaving a campaign waits while "
         "a hero is held on the mouse", static_cast<unsigned long long>(kHeroDragRender));
}

void DragWatchFrame() { InterlockedIncrement(&g_frame); }

bool DragHeld() { return g_frame - g_drawn_in <= 1; }

}  // namespace ddc
