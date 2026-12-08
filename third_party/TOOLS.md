# Vendored tools

Everything here is self-contained — nothing was installed machine-wide, no registry changes, no
PATH edits. Delete the folder and the machine is back to how it was. None of it came from the
Microsoft Store.

Re-download with the URLs below if the folder is ever cleared; the installer archives themselves
were deleted after extraction to save ~800 MB.

| Tool | Version | License | Source |
|---|---|---|---|
| Ghidra | 12.1.3 (build 20260817) | Apache 2.0 | `github.com/NationalSecurityAgency/ghidra/releases/download/Ghidra_12.1.3_build/ghidra_12.1.3_PUBLIC_20260817.zip` |
| Eclipse Temurin JDK | 21.0.12.1+1 LTS | GPLv2+CE | `api.adoptium.net/v3/binary/latest/21/ga/windows/x64/jdk/hotspot/normal/eclipse` |
| x64dbg | snapshot 2026-05-27 | GPLv3 | `github.com/x64dbg/x64dbg/releases/download/2026.05.27/snapshot_2026-05-27_12-11.zip` |
| ReClass.NET | v1.2 | MIT | `github.com/ReClassNET/ReClass.NET/releases/download/v1.2/ReClass.NET.rar` |
| MinHook | master | BSD-2-Clause | `github.com/TsudaKageyu/minhook` |
| vswhere | latest | MIT | `github.com/microsoft/vswhere/releases/latest/download/vswhere.exe` |
| 7-Zip | 23.01 | LGPL | `7-zip.org/a/7z2301-x64.exe` |

## What each is for

**Ghidra** + **JDK** — the decompiler. `..\Analyze-Ghidra.ps1` runs headless analysis once; after
that open `ghidra_12.1.3_PUBLIC\ghidraRun.bat` and the project loads already analysed. Ghidra's PE
analysers parse MSVC RTTI natively, so the ~4,600 classes arrive as real types with named vtables.
Pair it with `..\tools\ghidra_apply_leaked_names.py` (run inside Ghidra) to name the ~630 functions
that leak through lambda RTTI.

**x64dbg** — runtime debugging: `release\x64\x64dbg.exe`. Breakpoints on the message handlers,
stepping through `Battle::UpdateControl`, inspecting objects while a raid runs.

**ReClass.NET** — `reclass\x64\ReClass.NET.exe`. Maps C++ class field layouts against a live
process. Needed for the offsets a co-op mod actually depends on: which field of `Actor` holds the
rank, where the hero GUID lives, what `Battle` tracks as the current turn. Attach it to a running
`Darkest.exe` and pull in a `this` pointer from the probe logs.

**MinHook** — inline hooking for non-virtual functions, when a vtable swap is not enough. Vendored,
not yet wired into the build.

**7-Zip** — only here because ReClass.NET ships as a `.rar` and Windows' bundled `tar` has no RAR
support.

**vswhere** — `vcvars64.bat` calls a bare `vswhere.exe`, which is missing from this machine's
Visual Studio Installer directory. `..\Build.ps1` puts this copy on PATH so the toolchain resolves.
