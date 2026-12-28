# Build detail_bench and ui_tests first. Set the same runtime PATH as the desktop app.
param(
    [string]$BuildDir = (Join-Path $PSScriptRoot '../../build-phase1'),
    [switch]$AfterFirst,
    [switch]$StartupOnly,
    [switch]$WithNetwork
)
$ErrorActionPreference = 'Stop'
$build = (Resolve-Path -LiteralPath $BuildDir).Path
$out = Join-Path $build ('detail-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
$keys = 'QT_QPA_PLATFORM','QT_QPA_FONTDIR','QT_QUICK_BACKEND','SR_DETAIL_PREVIEW',
        'SR_VIDEO_DISABLE_DETAIL','SR_VIDEO_DISABLE_REFINE','SR_VIDEO_DISABLE_RETUNE',
        'SR_VIDEO_DISABLE_HRD','SR_ADAPTIVE_RUNS','SR_ADAPTIVE_WEAK'
$saved = @{}
foreach ($key in $keys) { $saved[$key] = [Environment]::GetEnvironmentVariable($key) }
try {
    $env:QT_QPA_PLATFORM = 'offscreen'
    $env:QT_QPA_FONTDIR = "$env:WINDIR/Fonts"
    $env:QT_QUICK_BACKEND = 'software'
    $env:SR_VIDEO_DISABLE_HRD = $null
    $env:SR_VIDEO_DISABLE_RETUNE = $null
    $env:SR_VIDEO_DISABLE_REFINE = $null
    $arguments = @()
    $expected = 30
    if ($StartupOnly) {
        $arguments = @('--startup')
        $expected = 6
    }
    $order = if ($AfterFirst) { 'after','before' } else { 'before','after' }
    foreach ($mode in $order) {
        $env:SR_VIDEO_DISABLE_DETAIL = if ($mode -eq 'before') { '1' } else { $null }
        $dir = New-Item -ItemType Directory -Path (Join-Path $out $mode)
        $env:SR_DETAIL_PREVIEW = $dir.FullName
        $csv = "$out/$mode.csv"
        & "$build/detail_bench.exe" @arguments > $csv 2> "$dir/codec.log"
        if ($LASTEXITCODE -or @(Import-Csv $csv).Count -ne $expected -or
            @(Import-Csv $csv | Where-Object backend -ne 'mf').Count) {
            throw "Incomplete fixed-sequence test or backend change. Check $dir/codec.log"
        }
    }
    if ($WithNetwork) {
        $env:SR_ADAPTIVE_RUNS = '3'
        foreach ($mbps in 2,4) {
            $env:SR_ADAPTIVE_WEAK = if ($mbps -eq 2) { '1' } else { $null }
            foreach ($mode in $order) {
                $env:SR_VIDEO_DISABLE_DETAIL = if ($mode -eq 'before') { '1' } else { $null }
                $log = "$out/$mode$mbps.log"
                & "$build/ui_tests.exe" adaptiveQuality -o "$log,txt"
                if ($LASTEXITCODE) { throw "Network test failed. Check $log" }
            }
            & "$PSScriptRoot/Summarize-Adaptive.ps1" -Before "$out/before$mbps.log" -After "$out/after$mbps.log" `
                -Csv "$out/network-$mbps.csv" | Format-Table | Out-Host
        }
    }
    Write-Output $out
} finally {
    foreach ($key in $keys) { [Environment]::SetEnvironmentVariable($key, $saved[$key]) }
}
