<#
.SYNOPSIS
  (Re)builds DarkestDungeon2 as a hardlink clone of the live install.

.DESCRIPTION
  Same trick as Relink-Menace2.ps1: the player-2 install is not a copy, it is
  ~12,500 hardlinks into the main install. Two directory entries, one set of
  blocks on disk. A full copy costs 3.6 GB and several minutes; this costs a few
  MB of directory metadata and a few seconds, so it is cheap enough to rerun
  whenever anything looks out of sync.

  WHY IT HAS TO BE RERUN
  A Steam update REPLACES files rather than writing through the links. The main
  install gets brand new files and the clone silently keeps the old ones -- so P2
  runs different game code than P1. That is what happened here: the clone was
  left on the Aug 2 build while the live install moved to Aug 30, and it presents
  as saves not loading between instances, or desyncs with no obvious cause.
  Rerun this after every game update.

  WHAT IS *NOT* LINKED
  Darkest Dungeon writes several files inside its own install directory. Those
  must stay separate per instance -- if they were linked, both processes would
  write through the same inode and destroy each other's logs. See $CloneOwned.

  The mod itself (dbghelp.dll) is deliberately NOT linked either: Build.ps1
  -Install writes a new file, which would break the link and leave P2 running a
  stale mod. Build.ps1 installs to both instead.

.EXAMPLE
  .\Link-P2Install.ps1
  .\Link-P2Install.ps1 -WhatIf
#>
[CmdletBinding(SupportsShouldProcess = $true)]
param(
    # Default: $env:DD_STEAM_COMMON\DarkestDungeon, else C:\Games\steamapps\common\DarkestDungeon.
    [string]$Source = '',
    # Default: <Source>2.
    [string]$Target = ''
)
if (-not $Source) {
    $common = if ($env:DD_STEAM_COMMON) { $env:DD_STEAM_COMMON } else { 'C:\Games\steamapps\common' }
    $Source = Join-Path $common 'DarkestDungeon'
}
if (-not $Target) { $Target = $Source + '2' }

$ErrorActionPreference = 'Stop'

# Written by the game or the mod at runtime. Never linked; the clone keeps its own.
$CloneOwned = @(
    'app.log', 'app.log.bak', 'crash_detection',
    'ddcoop.log', 'ddcoop_rtti.txt', 'ddcoop.ini', 'dbghelp.dll'
)
# Dev material -- has no business inside the P2 game install.
$ExcludeDirs = @('_CoopModDev')

# --- preconditions --------------------------------------------------------
if (-not (Test-Path (Join-Path $Source '_windows\win64\Darkest.exe'))) {
    throw "source install not found: $Source"
}
if (Get-Process Darkest -ErrorAction SilentlyContinue) {
    throw 'Darkest.exe is running. Close it first -- its files are locked.'
}
if ((Split-Path -Qualifier $Source) -ne (Split-Path -Qualifier $Target)) {
    throw "hardlinks require one volume: $Source and $Target are on different drives."
}

Add-Type -Namespace Win32 -Name Fs -MemberDefinition @'
[DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
public static extern bool CreateHardLinkW(string lpFileName, string lpExistingFileName, IntPtr lpSecurityAttributes);
'@

$sw = [Diagnostics.Stopwatch]::StartNew()

# --- enumerate the source -------------------------------------------------
Write-Host "scanning $Source ..."
$srcRoot = (Get-Item $Source).FullName.TrimEnd('\')
$prefix = $srcRoot.Length + 1

function Excluded([string]$full) {
    foreach ($d in $ExcludeDirs) {
        if ($full.StartsWith((Join-Path $srcRoot $d), [StringComparison]::OrdinalIgnoreCase)) { return $true }
    }
    return $false
}

$srcDirs = Get-ChildItem $srcRoot -Recurse -Directory -Force |
    Where-Object { -not (Excluded $_.FullName) }
$srcFiles = Get-ChildItem $srcRoot -Recurse -File -Force |
    Where-Object { -not (Excluded $_.FullName) -and $CloneOwned -notcontains $_.Name }

Write-Host ("  {0:N0} directories, {1:N0} files to link" -f $srcDirs.Count, $srcFiles.Count)

if (-not $PSCmdlet.ShouldProcess($Target, "rebuild as hardlink clone of $Source")) { return }

# --- clear the clone, preserving what it owns -----------------------------
if (Test-Path $Target) {
    Write-Host "clearing old clone contents (clone-owned files preserved)..."
    Get-ChildItem $Target -Recurse -File -Force |
        Where-Object { $CloneOwned -notcontains $_.Name } |
        Remove-Item -Force -ErrorAction SilentlyContinue
} else {
    New-Item -ItemType Directory -Force -Path $Target | Out-Null
}

# --- mirror the directory tree -------------------------------------------
foreach ($d in $srcDirs) {
    $rel = $d.FullName.Substring($prefix)
    $dest = Join-Path $Target $rel
    if (-not (Test-Path $dest)) { New-Item -ItemType Directory -Force -Path $dest | Out-Null }
}

# --- link the files -------------------------------------------------------
Write-Host "linking..."
$linked = 0
$failed = @()
foreach ($f in $srcFiles) {
    $rel = $f.FullName.Substring($prefix)
    $dest = Join-Path $Target $rel
    if (Test-Path $dest) { Remove-Item $dest -Force -ErrorAction SilentlyContinue }
    if ([Win32.Fs]::CreateHardLinkW($dest, $f.FullName, [IntPtr]::Zero)) {
        $linked++
    } else {
        $failed += $rel
    }
}

$sw.Stop()

# --- verify ---------------------------------------------------------------
$srcExe = Get-Item (Join-Path $Source '_windows\win64\Darkest.exe')
$dstExe = Get-Item (Join-Path $Target '_windows\win64\Darkest.exe')
$logical = ($srcFiles | Measure-Object Length -Sum).Sum

Write-Host ''
Write-Host ("linked {0:N0} files in {1:N1}s" -f $linked, $sw.Elapsed.TotalSeconds) -ForegroundColor Green
Write-Host ("disk saved: ~{0:N2} GB (clone is directory metadata only)" -f ($logical / 1GB)) -ForegroundColor Green

if ($failed.Count) {
    Write-Host "$($failed.Count) file(s) failed to link:" -ForegroundColor Red
    $failed | Select-Object -First 10 | ForEach-Object { Write-Host "  $_" }
}

if ($srcExe.Length -eq $dstExe.Length -and $srcExe.LastWriteTime -eq $dstExe.LastWriteTime) {
    Write-Host ("P2 now matches the live build ({0:N0} bytes, {1})" -f $dstExe.Length, $dstExe.LastWriteTime) -ForegroundColor Green
} else {
    Write-Host 'clone STILL differs from the source -- investigate.' -ForegroundColor Red
    exit 1
}

$dll = Join-Path $Target '_windows\win64\dbghelp.dll'
if (-not (Test-Path $dll)) {
    Write-Host "note: the mod is not installed in P2 yet -- run .\Build.ps1 -Install" -ForegroundColor Yellow
}
