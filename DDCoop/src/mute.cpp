// [diag] mute=1 (developer test only): this game's own sound is muted in Windows' per-program
// volume (its audio session), so test games on the hidden desktop make no noise. Nothing of the
// game's own sound settings changes -- those are shared with the player's own campaigns
// (Documents\Darkest\persist.options.json) -- and other programs are not touched.
#include "mute.h"

#include <windows.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>

#include "ini_gate.h"

#pragma comment(lib, "ole32.lib")
#include "log.h"

namespace ddc {
namespace {

// Every audio session of THIS process, muted; returns how many there are (-1: no device).
int MuteOwnSessions() {
    int found = -1;
    IMMDeviceEnumerator* en = nullptr;
    IMMDevice* dev = nullptr;
    IAudioSessionManager2* mgr = nullptr;
    IAudioSessionEnumerator* list = nullptr;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                   __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&en))) &&
        SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) &&
        SUCCEEDED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                reinterpret_cast<void**>(&mgr))) &&
        SUCCEEDED(mgr->GetSessionEnumerator(&list))) {
        found = 0;
        int n = 0;
        list->GetCount(&n);
        const DWORD me = GetCurrentProcessId();
        for (int i = 0; i < n; ++i) {
            IAudioSessionControl* c = nullptr;
            IAudioSessionControl2* c2 = nullptr;
            ISimpleAudioVolume* vol = nullptr;
            DWORD pid = 0;
            if (SUCCEEDED(list->GetSession(i, &c)) &&
                SUCCEEDED(c->QueryInterface(__uuidof(IAudioSessionControl2), reinterpret_cast<void**>(&c2))) &&
                SUCCEEDED(c2->GetProcessId(&pid)) && pid == me &&
                SUCCEEDED(c->QueryInterface(__uuidof(ISimpleAudioVolume), reinterpret_cast<void**>(&vol)))) {
                BOOL muted = FALSE;
                vol->GetMute(&muted);
                if (!muted) vol->SetMute(TRUE, nullptr);
                ++found;
            }
            if (vol) vol->Release();
            if (c2) c2->Release();
            if (c) c->Release();
        }
    }
    if (list) list->Release();
    if (mgr) mgr->Release();
    if (dev) dev->Release();
    if (en) en->Release();
    return found;
}

}  // namespace

void PollMute() {
    static int mode = -1;
    static int tries = -2;
    static DWORD next = 0;
    if (mode < 0) {
        char ini[MAX_PATH] = {};
        GetModuleFileNameA(nullptr, ini, sizeof(ini));
        char* slash = strrchr(ini, '\\');
        if (slash) slash[1] = 0;
        strcat_s(ini, "ddcoop.ini");
        mode = static_cast<int>(DdcIniInt("diag", "mute", 0, ini));
    }
    if (mode != 1) return;
    const DWORD now = GetTickCount();
    if (now < next) return;
    next = now + 5000;                       // sessions can appear later (a new sound device too)
    const HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const int n = MuteOwnSessions();
    if (SUCCEEDED(co)) CoUninitialize();
    if (n != tries) {                        // said once per change
        tries = n;
        if (n > 0) Logf("mute: TEST -- this game's sound is muted (%d audio session(s) of its own, "
                        "Windows' per-program volume)", n);
        else Logf("mute: TEST -- no audio session of this game yet%s", n < 0 ? " (no sound device)" : "");
    }
}

}  // namespace ddc
