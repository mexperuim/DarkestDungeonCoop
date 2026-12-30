<#
.SYNOPSIS
  Runs a Ghidra script against the already-analysed Darkest.exe project.

.DESCRIPTION
  Analyze-Ghidra.ps1 does the expensive one-time import and analysis. This runs
  scripts against that result with -noanalysis, so each invocation is seconds
  rather than an hour.

.EXAMPLE
  .\Run-GhidraScript.ps1 HarvestLambdaNames.java
  .\Run-GhidraScript.ps1 DecompileTargets.java -Args 'name:UpdateControl','@ENET: server start'
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory = $true, Position = 0)]
    [string]$Script,
    [string[]]$Args = @(),
    # The analysed project for the CURRENT game build (2026-11-06, 6AE4C882): names
    # from tools\ghidra_names.py + ApplyNames.java. Older builds, kept for matching:
    # DD1 (2026-08-30), DD1_6AA18626 (09-14), DD1_6AB13309 (09-23).
    [string]$ProjectName = 'DD1_6AE4C882',
    [string]$MaxMem = '8G',
    [switch]$ReadOnly
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)   # the repo root (this is scripts\ghidra)
$tp = Join-Path $root 'third_party'

$jdk = Get-ChildItem $tp -Directory -Filter 'jdk-*' | Select-Object -First 1
$ghidra = Get-ChildItem $tp -Directory -Filter 'ghidra_*_PUBLIC' | Select-Object -First 1
if (-not $jdk -or -not $ghidra) { throw "bundled JDK or Ghidra missing under $tp" }

$headless = Join-Path $ghidra.FullName 'support\analyzeHeadless.bat'
$projDir = Join-Path $tp 'ghidra_project'
if (-not (Test-Path (Join-Path $projDir "$ProjectName.gpr"))) {
    throw "no analysed project at $projDir\$ProjectName.gpr -- run scripts\ghidra\Analyze-Ghidra.ps1 first"
}

$scriptDir = $PSScriptRoot
if (-not (Test-Path (Join-Path $scriptDir $Script))) {
    throw "script not found: $scriptDir\$Script"
}

$env:JAVA_HOME = $jdk.FullName
$env:GHIDRA_HEADLESS_MAXMEM = $MaxMem

$log = Join-Path $root ('research\ghidra_' + [IO.Path]::GetFileNameWithoutExtension($Script) + '.log')

# Script args are passed positionally after the script name.
$postScript = @($Script) + $Args
$quoted = ($postScript | ForEach-Object { '"' + $_ + '"' }) -join ' '

$cmd = "`"$headless`" `"$projDir`" $ProjectName -process Darkest.exe -noanalysis " +
       "-scriptPath `"$scriptDir`" -postScript $quoted"
if ($ReadOnly) { $cmd += ' -readOnly' }

Write-Host "running $Script $($Args -join ' ')"
$sw = [Diagnostics.Stopwatch]::StartNew()
& cmd.exe /c $cmd *> $log
$code = $LASTEXITCODE
$sw.Stop()

# Ghidra logs a lot of framework noise; surface only the script's own output.
Get-Content $log |
    Where-Object { $_ -match 'INFO\s+(===|\s{2,}|wrote|no match|symbols|containing|renamed|resolved|xrefs)' -or $_ -match 'ERROR|Exception' } |
    ForEach-Object { Write-Host "  $($_ -replace '^\s*INFO\s+','' -replace '\s+\(GhidraScript\)\s*$','')" }

Write-Host ("done in {0:N1}s (exit {1}) -- full log: {2}" -f $sw.Elapsed.TotalSeconds, $code, $log)
if ($code -ne 0) { throw "ghidra script failed; see $log" }
