<#
.SYNOPSIS
  Runs Ghidra headless analysis over Darkest.exe.

.DESCRIPTION
  Builds a Ghidra project at third_party\ghidra_project containing an analysed
  Darkest.exe. Expect 30-90 minutes for a 13 MB .text section; run it once and
  leave it. Afterwards, open the project in the Ghidra GUI
  (third_party\ghidra_12.1.3_PUBLIC\ghidraRun.bat) to browse decompiled code --
  the analysis is already done, so it opens fast.

  Ghidra's Windows PE analysers parse RTTI natively, so the ~4,600 classes come
  through as real types with named vtables. tools\apply_names.py then feeds in
  the 630 function names recovered from lambda RTTI, which Ghidra cannot get on
  its own -- that combination is what makes this binary readable.

  Everything is self-contained: the bundled Temurin JDK is used via JAVA_HOME,
  nothing is installed machine-wide.

.EXAMPLE
  scripts\ghidra\Analyze-Ghidra.ps1
  scripts\ghidra\Analyze-Ghidra.ps1 -Force        # discard and re-analyse
#>
[CmdletBinding()]
param(
    [string]$Exe = 'C:\Games\steamapps\common\DarkestDungeon\_windows\win64\Darkest.exe',
    [string]$ProjectName = 'DD1',
    [switch]$Force,
    [string]$MaxMem = '8G'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)   # the repo root (this is scripts\ghidra)
$tp = Join-Path $root 'third_party'

$jdk = Get-ChildItem $tp -Directory -Filter 'jdk-*' | Select-Object -First 1
if (-not $jdk) { throw "no bundled JDK under $tp" }
$ghidra = Get-ChildItem $tp -Directory -Filter 'ghidra_*_PUBLIC' | Select-Object -First 1
if (-not $ghidra) { throw "no Ghidra under $tp" }

$headless = Join-Path $ghidra.FullName 'support\analyzeHeadless.bat'
if (-not (Test-Path $headless)) { throw "analyzeHeadless.bat not found at $headless" }
if (-not (Test-Path $Exe)) { throw "target not found: $Exe" }

$projDir = Join-Path $tp 'ghidra_project'
if ($Force -and (Test-Path $projDir)) {
    Write-Host "removing existing project..."
    Remove-Item $projDir -Recurse -Force
}
New-Item -ItemType Directory -Force -Path $projDir | Out-Null

$logDir = Join-Path $root 'research'
New-Item -ItemType Directory -Force -Path $logDir | Out-Null
$log = Join-Path $logDir 'ghidra_analysis.log'

$env:JAVA_HOME = $jdk.FullName
$env:GHIDRA_HEADLESS_MAXMEM = $MaxMem

Write-Host "JDK:      $($jdk.Name)"
Write-Host "Ghidra:   $($ghidra.Name)"
Write-Host "project:  $projDir\$ProjectName"
Write-Host "target:   $Exe"
Write-Host "log:      $log"
Write-Host ''
Write-Host 'analysing -- this takes 30-90 minutes.' -ForegroundColor Yellow

$sw = [Diagnostics.Stopwatch]::StartNew()
& cmd.exe /c "`"$headless`" `"$projDir`" $ProjectName -import `"$Exe`" -analysisTimeoutPerFile 7200 -loader PeLoader" *> $log
$code = $LASTEXITCODE
$sw.Stop()

Write-Host ("finished in {0:N1} minutes (exit {1})" -f $sw.Elapsed.TotalMinutes, $code)
if (Test-Path $log) {
    Write-Host '--- last 15 log lines ---'
    Get-Content $log -Tail 15 | ForEach-Object { Write-Host "  $_" }
}
if ($code -ne 0) { throw "ghidra headless failed (exit $code); see $log" }

Write-Host ''
Write-Host "open it with: $($ghidra.FullName)\ghidraRun.bat" -ForegroundColor Green
