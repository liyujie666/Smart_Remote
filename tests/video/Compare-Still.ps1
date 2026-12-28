# Run the same Release binary with and without idle refinement. Set PATH
# for the application's Qt, MinGW, FFmpeg and OpenSSL runtime first.
param(
    [string]$BuildDir = (Join-Path $PSScriptRoot '../../build-phase1'),
    [switch]$AfterFirst,
    # Compare content processing instead, keeping idle refinement enabled.
    [switch]$CompareDetail
)
$ErrorActionPreference = 'Stop'
$executable = (Resolve-Path -LiteralPath (Join-Path $BuildDir 'ui_tests.exe')).Path
$out = Join-Path (Split-Path -Parent $executable) ('still-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
$saved = @{}
foreach ($key in 'QT_QPA_PLATFORM','QT_QPA_FONTDIR','QT_QUICK_BACKEND','SR_VIDEO_DISABLE_REFINE',
                 'SR_STILL_BENCHMARK','SR_STILL_PREVIEW','SR_VIDEO_DISABLE_RETUNE','SR_VIDEO_DISABLE_HRD',
                 'SR_VIDEO_DISABLE_DETAIL') {
    $saved[$key] = [Environment]::GetEnvironmentVariable($key)
}
try {
    $env:QT_QPA_PLATFORM = 'offscreen'
    $env:QT_QPA_FONTDIR = "$env:WINDIR/Fonts"
    $env:QT_QUICK_BACKEND = 'software'
    $env:SR_STILL_BENCHMARK = '1'
    $env:SR_VIDEO_DISABLE_RETUNE = $null
    $env:SR_VIDEO_DISABLE_HRD = $null
    $order = if ($AfterFirst) { 'after','before' } else { 'before','after' }
    $rows = foreach ($name in $order) {
        $dir = New-Item -ItemType Directory -Path (Join-Path $out $name)
        $env:SR_STILL_PREVIEW = $dir.FullName
        $env:SR_VIDEO_DISABLE_REFINE = if (!$CompareDetail -and $name -eq 'before') { '1' } else { $null }
        if ($CompareDetail) {
            $env:SR_VIDEO_DISABLE_DETAIL = if ($name -eq 'before') { '1' } else { $null }
        }
        $log = Join-Path $dir.FullName 'run.txt'
        & $executable staticQuality -o "$log,txt"
        if ($LASTEXITCODE) { throw "Failed $name test. Check $log" }
        foreach ($line in Get-Content -LiteralPath $log) {
            if ($line -notmatch 'staticQuality\(\) still (\d.+)$') { continue }
            $v = $Matches[1].Trim() -split '\s+'
            if ($v.Count -ne 14) { throw "Unexpected data in $log" }
            [pscustomobject]@{
                mode=$name
                height=$v[0]
                link_kbps=$v[1]
                offset=$v[2]
                stage=@{'0'='initial';'2'='stopped';'4'='brief'}[$v[3]]
                first_mae=$v[4]
                final_mae=$v[5]
                extra_frames=$v[6]
                extra_bytes=$v[7]
                peak_extra_bytes=$v[8]
                extra_idrs=$v[9]
                settled_ms=$v[10]
                resume_ms=$v[11]
                motion_max_gap_ms=$v[12]
                motion_frames=$v[13]
            }
        }
    }
    $baseExtras = $rows | Where-Object { $_.mode -eq 'before' -and [int]$_.extra_frames }
    if ($rows.Count -ne 36 -or ([bool]$baseExtras -ne [bool]$CompareDetail) -or
        -not ($rows | Where-Object { $_.mode -eq 'after' -and [int]$_.extra_frames })) {
        throw "Incomplete run or unsupported hardware. Inspect $out"
    }
    $rows | Export-Csv -LiteralPath "$out/still.csv" -Encoding utf8
    Write-Output "$out/still.csv"
} finally {
    foreach ($key in $saved.Keys) { [Environment]::SetEnvironmentVariable($key, $saved[$key]) }
}
