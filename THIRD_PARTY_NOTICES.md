# Third-party notices

DD Co-op includes or builds against the following components. Each keeps its own licence;
the full texts are in the folders listed.

| Component | Version | Licence | Used for | Licence text |
| --- | --- | --- | --- | --- |
| [Dear ImGui](https://github.com/ocornut/imgui) | 1.90.9 | MIT | the in-game panel | `third_party/imgui/LICENSE.txt` |
| [MinHook](https://github.com/TsudaKageyu/minhook) | — | BSD-2-Clause | hooking the game's functions | `third_party/minhook/LICENSE.txt` |
| [SDL2](https://www.libsdl.org/) (headers + import library) | 2.30.6 | zlib | the game's window and input | `third_party/SDL2/COPYING.txt` |
| [stb_image](https://github.com/nothings/stb) | 2.30 | public domain / MIT | loading the panel's images | the end of `third_party/stb_image.h` |
| [vswhere](https://github.com/microsoft/vswhere) | — | MIT | build only: finds the MSVC toolchain | <https://github.com/microsoft/vswhere/blob/main/LICENSE.txt> |

The released `dbghelp.dll` contains Dear ImGui, MinHook and stb_image; SDL2 itself is the game's
own copy. vswhere is never shipped.
