# PowerShell 7, no Qt or network. Pass -Baseline a directory containing
# stream_control.cpp and sr/stream_control.h for a paired comparison.
# -Recovery selects the 17-stage recovery matrix for four frame/delay profiles.
param(
    [string]$Baseline,
    [string]$Compiler = 'D:/Qt/Tools/mingw1310_64/bin/g++.exe',
    [string]$OutputDir = '',
    [switch]$Recovery
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath "$PSScriptRoot/../..").Path
if (!$OutputDir) {
    $OutputDir = Join-Path $root ('build-video-network-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
}
New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null
$out = (Resolve-Path -LiteralPath $OutputDir).Path
$oldPath = $env:Path
try {
    $env:Path = "$(Split-Path -Parent $Compiler);$oldPath"
    $versions = if ($Baseline) { 'before', 'after' } else { 'after' }
    $expectedRows = if ($Recovery) { 4 * 17 } else { 28 }
    foreach ($version in $versions) {
        if ((Test-Path -LiteralPath "$out/$version.csv") -or (Test-Path -LiteralPath "$out/$version.exe")) {
            throw "Existing replay in $out. Use a fresh -OutputDir to preserve reference results."
        }
    }
    foreach ($version in $versions) {
        $session = if ($version -eq 'before') { (Resolve-Path -LiteralPath $Baseline).Path } else { "$root/sdk/session" }
        $include = if ($version -eq 'before') { $session } else { "$session/include" }
        $exe = "$out/$version.exe"
        $csv = "$out/$version.csv"
        # The SDK headers require C++20 (std::span and defaulted equality).
        & $Compiler -std=c++20 -O2 -DNDEBUG "-I$include" "-I$root/sdk/wire/include" `
            "$PSScriptRoot/network.cpp" "$session/stream_control.cpp" -o $exe
        if ($LASTEXITCODE) { throw "Replay build failed for $version" }
        if ($Recovery) { & $exe --recovery > $csv } else { & $exe > $csv }
        if ($LASTEXITCODE -or @(Import-Csv -LiteralPath $csv).Count -ne $expectedRows) {
            throw "Incomplete replay for $version"
        }
        Write-Output $csv
    }
} finally {
    $env:Path = $oldPath
}
