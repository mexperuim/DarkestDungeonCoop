<#
.SYNOPSIS
  Builds DDCoop (the proxy dbghelp.dll) with the MSVC 2022 Build Tools.

.DESCRIPTION
  Produces build\dbghelp.dll. With -Install it is copied next to Darkest.exe
  together with ddcoop.ini.

  The output is deliberately named dbghelp.dll: Darkest.exe imports exactly one
  function from it (MiniDumpWriteDump), dbghelp is not a KnownDLL, and the
  application directory is searched first -- so the mod loads with no injector
  and no patched game binary.

.EXAMPLE
  .\Build.ps1 -Install
#>
[CmdletBinding()]
param(
    [switch]$Install,
    # With -Install: the test clones only. The main install is also the player's own
    # Steam game; it keeps its release build unless a test needs it (4+ players).
    [switch]$ClonesOnly,
    [switch]$Clean,
    # A developer build: listens to every [diag]/[experiment]/[probe] setting, which
    # the test harness needs (tools\coop.py). The default build is the RELEASE one and
    # ignores them all (DDCoop\src\ini_gate.h). make_release.py refuses a -Dev build.
    [switch]$Dev,
    [ValidateSet('Debug', 'Release')]
    [string]$Config = 'Release',
    # The game install. Default: $env:DD_STEAM_COMMON\DarkestDungeon, else the install this
    # repository sits in, else C:\Games\steamapps\common\DarkestDungeon (docs\DEV-RIG.md).
    [string]$GameDir = '',
    # The test clones default to <GameDir>2 .. <GameDir>8 (tools\Link-P2Install.ps1 makes them).
    [string]$P2Dir = '',
    [string]$P3Dir = '',
    [string]$P4Dir = ''
)

$ErrorActionPreference = 'Stop'
if (-not $GameDir) {
    $repoParent = Split-Path -Parent $PSScriptRoot
    if ($env:DD_STEAM_COMMON) { $GameDir = Join-Path $env:DD_STEAM_COMMON 'DarkestDungeon' }
    elseif (Test-Path (Join-Path $repoParent '_windows\win64\Darkest.exe')) { $GameDir = $repoParent }
    else { $GameDir = 'C:\Games\steamapps\common\DarkestDungeon' }
}
if (-not $P2Dir) { $P2Dir = $GameDir + '2' }
if (-not $P3Dir) { $P3Dir = $GameDir + '3' }
if (-not $P4Dir) { $P4Dir = $GameDir + '4' }
$root = Split-Path -Parent $MyInvocation.MyCommand.Definition
$src = Join-Path $root 'DDCoop\src'
$tp  = Join-Path $root 'third_party'
$out = Join-Path $root 'build'
$obj = Join-Path $out 'obj'

if ($Clean -and (Test-Path $out)) {
    Remove-Item $out -Recurse -Force
    Write-Host "cleaned $out"
}
New-Item -ItemType Directory -Force -Path $obj | Out-Null

# --- locate the toolchain -------------------------------------------------
$vcvars = @(
    'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
    'C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat'
    'C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat'
    'C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat'
) | Where-Object { Test-Path $_ } | Select-Object -First 1

# Anywhere else (another edition, a newer Visual Studio, a CI runner): ask vswhere.
if (-not $vcvars) {
    $vswhere = @(
        (Join-Path $PSScriptRoot 'third_party\vswhere.exe')
        "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    ) | Where-Object { Test-Path $_ } | Select-Object -First 1
    if ($vswhere) {
        $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($vsPath) {
            $candidate = Join-Path ($vsPath | Select-Object -First 1) 'VC\Auxiliary\Build\vcvars64.bat'
            if (Test-Path $candidate) { $vcvars = $candidate }
        }
    }
}

if (-not $vcvars) {
    throw 'vcvars64.bat not found. Install the VS 2022 Build Tools with the C++ x64 workload.'
}
Write-Host "toolchain: $vcvars"

$sources = Get-ChildItem -Path $src -Filter *.cpp | ForEach-Object { $_.FullName }

# Dear ImGui and its SDL2 + OpenGL3 backends, for the in-game panel. The demo
# window is deliberately left out: it is a large translation unit that ships
# nothing the mod uses.
$imgui = Join-Path $tp 'imgui'
if (Test-Path $imgui) {
    $sources += @(
        (Join-Path $imgui 'imgui.cpp'),
        (Join-Path $imgui 'imgui_draw.cpp'),
        (Join-Path $imgui 'imgui_tables.cpp'),
        (Join-Path $imgui 'imgui_widgets.cpp'),
        (Join-Path $imgui 'backends\imgui_impl_sdl2.cpp'),
        (Join-Path $imgui 'backends\imgui_impl_opengl3.cpp')
    )
}
if (-not $sources) { throw "no sources under $src" }

# MinHook, for inline-hooking the non-virtual functions that vtable swaps cannot
# reach (Darkest::EnableMultiplayer, Battle::UpdateControl). hde32.c is x86-only.
$mh = Join-Path $root 'third_party\minhook'
if (Test-Path $mh) {
    $sources += @(
        (Join-Path $mh 'src\buffer.c')
        (Join-Path $mh 'src\hook.c')
        (Join-Path $mh 'src\trampoline.c')
        (Join-Path $mh 'src\hde\hde64.c')
    ) | Where-Object { Test-Path $_ }
} else {
    Write-Warning "MinHook not found at $mh -- inline hooks will not build"
}

$cl = @(
    '/nologo', '/MP8', '/std:c++17', '/EHsc', '/W4', '/GS-', '/permissive-'
    '/DWIN32_LEAN_AND_MEAN', '/D_CRT_SECURE_NO_WARNINGS', '/D_CRT_RAND_S'
    ('/I"' + (Join-Path $mh 'include') + '"')
)
# ImGui and the SDL2 headers its backend needs. /W4 is kept for our own code but
# ImGui is third-party and warns freely, so it is compiled with warnings off --
# a wall of warnings from a dependency hides the ones that matter in ours.
$sdl = Join-Path $tp 'SDL2'
if (Test-Path $imgui) {
    $cl += @(('/I"' + $imgui + '"'),
             ('/I"' + (Join-Path $imgui 'backends') + '"'),
             ('/I"' + (Join-Path $sdl 'include') + '"'),
             '/wd4100', '/wd4127', '/wd4996', '/wd4244', '/wd4267')
}
# Every path in Unicode, in every file (see the header).
$cl += ('/FI"' + (Join-Path $src 'utf8_files.h') + '"')
if ($Dev) { $cl += '/DDDCOOP_DEV' }
if ($Config -eq 'Release') { $cl += @('/O2', '/DNDEBUG', '/MT') }
else { $cl += @('/Od', '/Zi', '/MTd', '/D_DEBUG') }

$dll = Join-Path $out 'dbghelp.dll'
$link = @('/DLL', "/OUT:$dll", '/NOLOGO', 'kernel32.lib', 'user32.lib', 'advapi32.lib', 'shell32.lib')
# A map file, so a crash address in a player's log ("dbghelp.dll + 0xC0474") can be
# turned into a function without rebuilding. Never shipped.
$link += ('/MAP:"' + [System.IO.Path]::ChangeExtension($dll, '.map') + '"')
# opengl32 for the renderer; SDL2.lib to satisfy the backend's SDL calls, which
# resolve at runtime against the SDL2.dll the game already loads.
if (Test-Path $imgui) {
    $link += @('opengl32.lib', ('"' + (Join-Path $sdl 'lib\x64\SDL2.lib') + '"'))
}
if ($Config -eq 'Debug') { $link += "/DEBUG" }

# vcvars only exports into a cmd session, so drive the whole compile from one.
#
# Through a RESPONSE FILE: cmd.exe refuses a command line over 8191 characters
# ("The input line is too long"), and the full source list crossed that on
# 2026-09-23 when effect_sync.cpp was added. cl reads @file as if typed.
$rsp = Join-Path $out 'cl.rsp'
$rspText = ($cl -join "`r`n") + "`r`n" + '/Fo"' + $obj + '\\"' + "`r`n" +
           (($sources | ForEach-Object { '"' + $_ + '"' }) -join "`r`n") + "`r`n" +
           '/link ' + ($link -join ' ')   # cl: /link and its options must share one line
Set-Content -Path $rsp -Value $rspText -Encoding ASCII
$args = '@"' + $rsp + '"'
# vcvars64.bat shells out to a bare `vswhere.exe`. This machine's VS Installer
# directory does not have one, so fall back to the copy in third_party.
$pathPrefix = ''
if (-not (Get-Command vswhere.exe -ErrorAction SilentlyContinue)) {
    $vswhere = Join-Path $root 'third_party'
    if (Test-Path (Join-Path $vswhere 'vswhere.exe')) {
        $pathPrefix = "set `"PATH=$vswhere;%PATH%`" && "
    }
}

$cmd = "$pathPrefix" + "call `"$vcvars`" >nul && cl $args"

# The rules the source has to keep: addresses in one file, a new protocol number for a
# changed network message (tools\check_source.py says which and what to do).
$python = Get-Command python -ErrorAction SilentlyContinue
if ($python) {
    & $python.Source (Join-Path $root 'tools\check_source.py')
    if ($LASTEXITCODE -ne 0) { throw 'source check failed -- see above' }
} else {
    Write-Warning 'python not found -- the source check was skipped'
}

Write-Host "building $Config -> $dll"
$log = & cmd.exe /c $cmd 2>&1
$code = $LASTEXITCODE
$log | ForEach-Object { Write-Host "  $_" }
if ($code -ne 0) { throw "build failed (exit $code)" }
if (-not (Test-Path $dll)) { throw "build reported success but $dll is missing" }

Write-Host ("built {0} ({1:N0} bytes)" -f $dll, (Get-Item $dll).Length) -ForegroundColor Green

if ($Install) {
    # P2 is a hardlink clone (Link-P2Install.ps1), but the mod is deliberately
    # NOT linked -- installing writes a new file, which would break the link and
    # leave P2 silently running the previous build. So install to both.
    $targets = @()
    if (-not $ClonesOnly) { $targets += $GameDir }
    if (Test-Path (Join-Path $P2Dir '_windows\win64\Darkest.exe')) { $targets += $P2Dir }
    if (Test-Path (Join-Path $P3Dir '_windows\win64\Darkest.exe')) { $targets += $P3Dir }
    if (Test-Path (Join-Path $P4Dir '_windows\win64\Darkest.exe')) { $targets += $P4Dir }
    # Players 5-8 (2026-12-06, the 8-player test bench): DarkestDungeon5..8.
    foreach ($n in 5..8) {
        $pn = "$GameDir$n"
        if (Test-Path (Join-Path $pn '_windows\win64\Darkest.exe')) { $targets += $pn }
    }

    foreach ($g in $targets) {
        $target = Join-Path $g '_windows\win64'
        if (-not (Test-Path (Join-Path $target 'Darkest.exe'))) {
            throw "Darkest.exe not found in $target"
        }
        Copy-Item $dll (Join-Path $target 'dbghelp.dll') -Force
        # Don't clobber a per-instance ini the user has tweaked -- but DO add
        # keys the template has gained since, or a new setting silently never
        # reaches an existing install and the mod runs on the default. That
        # cost a full test run once: turn_gate_ms was added to the template,
        # both installs kept their old ini, and the gate stayed off.
        $ini = Join-Path $target 'ddcoop.ini'
        $tmpl = Join-Path $root 'DDCoop\ddcoop.ini'
        if (-not (Test-Path $ini)) {
            Copy-Item $tmpl $ini -Force
        } else {
            $have = @(Get-Content $ini | ForEach-Object {
                if ($_ -match '^\s*([A-Za-z0-9_]+)\s*=') { $Matches[1] }
            })
            $missing = @(Get-Content $tmpl | Where-Object {
                $_ -match '^\s*([A-Za-z0-9_]+)\s*=' -and $have -notcontains $Matches[1]
            })
            if ($missing) {
                Add-Content $ini ''
                Add-Content $ini '; --- added by Build.ps1: new keys from the template ---'
                Add-Content $ini $missing
                Write-Host ("  added {0} new ini key(s): {1}" -f $missing.Count,
                    (($missing | ForEach-Object { ($_ -split '=')[0].Trim() }) -join ', ')) -ForegroundColor Yellow
            }
        }
        Write-Host "installed to $target" -ForegroundColor Green
    }
    if ($targets.Count -eq 0) { throw "no install to put the build in" }
    if ($targets.Count -eq 1 -and -not $ClonesOnly) {
        Write-Host "  (P2 clone not found -- run .\Link-P2Install.ps1 to create it)" -ForegroundColor Yellow
    }
    Write-Host "  remove with: Remove-Item '<install>\_windows\win64\dbghelp.dll','<install>\_windows\win64\ddcoop.ini'"
}
