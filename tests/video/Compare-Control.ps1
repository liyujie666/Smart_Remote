# PowerShell 7, MinGW / Qt / OpenSSL and the desktop FFmpeg runtime on PATH.
param(
    [string]$BuildDir = (Join-Path $PSScriptRoot '../../build-phase1'),
    [string]$BeforeExe,
    [string]$AfterExe,
    [string]$Clip,
    [int[]]$Seeds = @(733,1729,5963),
    [ValidateSet('clean','jitter','forward','one','three','burst','hd','hdclean','hdone','hdburst','hdslow')]
    [string[]]$Scenarios = @('clean','jitter','forward','one','three','burst','hd'),
    [switch]$SplitBaseline,
    [ValidateSet('marker','marker-ready')]
    [string]$Marker
)
$ErrorActionPreference = 'Stop'
$build = (Resolve-Path -LiteralPath $BuildDir).Path
$out = Join-Path $build ('control-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
New-Item -ItemType Directory -Path $out | Out-Null
if (!$AfterExe) { $AfterExe = "$build/control_bench.exe" }
$executables = @{after=(Resolve-Path -LiteralPath $AfterExe).Path}
if ($BeforeExe) { $executables.before = (Resolve-Path -LiteralPath $BeforeExe).Path }
$platform = $env:QT_QPA_PLATFORM
try {
    $env:QT_QPA_PLATFORM = 'offscreen'
    if ($Marker) {
        if ($Clip -or ($Scenarios | Where-Object { $_ -notlike 'hd*' })) {
            throw 'Marker mode needs 1080p scenarios and no external clip.'
        }
        $Clip = $Marker
        $SplitBaseline = $true
    } elseif (!$Clip) {
        $Clip = "$out/clip.bin"
        & "$build/loss_bench.exe" generate $Clip 2> "$out/generate.log"
        if ($LASTEXITCODE) { throw "Cannot generate reference pictures. Check $out/generate.log" }
    }
    if (!$Marker) { Get-FileHash -LiteralPath $Clip | Export-Csv "$out/clip.csv" }
    $rows = foreach ($i in 0..($Seeds.Count-1)) {
        $seed = $Seeds[$i]
        $order = if ($i % 2) { 'after','before' } else { 'before','after' }
        foreach ($version in $order) {
            $exe = $executables[$version]
            if (!$exe) { continue }
            $stem = "$out/$version-$seed"
            & $exe $Clip $seed @Scenarios > "$stem.csv" 2> "$stem.log"
            $result = @(Import-Csv -LiteralPath "$stem.csv")
            if ($LASTEXITCODE -or $result.Count -ne $Scenarios.Count) {
                throw "Incomplete run. Check $stem.csv and $stem.log"
            }
            foreach ($r in $result) {
                $split = $SplitBaseline.IsPresent -or $version -eq 'after'
                if ($r.ok -ne 1 -or $r.frames -ne 120 -or $r.acks -ne 120 -or
                    $r.issued -ne 96 -or $r.received -ne 96 -or $r.unmatched -ne 0 -or
                    ($Marker -and ($r.visible_n -ne 96 -or $r.decoded -ne 120)) -or
                    ($SplitBaseline -and ($r.proxy_n -ne 96 -or $r.fallbacks -ne 0)) -or
                    $r.pending -ne 0 -or $r.send_errors -ne 0 -or $r.keys -ne 24 -or
                    $r.mouse -ne 60 -or $r.releases -ne 12 -or $r.seed -ne $seed -or
                    ([int]$r.viewer_control -gt 0) -ne $split -or
                    ([int]$r.host_control_acks -gt 0) -ne $split) {
                    throw "Invalid transport or incomplete events. Check $stem.csv"
                }
                $r | Select-Object @{Name='version';Expression={$version}}, *
            }
        }
    }
    $rows | Export-Csv -LiteralPath "$out/control.csv"
    Write-Output "$out/control.csv"
} finally {
    $env:QT_QPA_PLATFORM = $platform
}
