# Windows Release. Qt, MinGW, OpenSSL and FFmpeg runtimes must be on PATH.
param(
    [string]$BuildDir = (Join-Path $PSScriptRoot '../../build-phase1'),
    [string]$BeforeExe,
    [string]$AfterExe,
    [string]$Clip,
    [int[]]$Seeds = @(733,1729,5963),
    [ValidateSet('fixed','live')]
    [string[]]$Modes = @('fixed','live'),
    [ValidateSet('hd','hdslow','hdclean','hdburst','hdone','three','clean')]
    [string[]]$Scenarios
)
$ErrorActionPreference = 'Stop'
$build = (Resolve-Path -LiteralPath $BuildDir).Path
$out = Join-Path $build ('fec-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
New-Item -ItemType Directory -Path $out | Out-Null
if (!$AfterExe) { $AfterExe = "$build/control_bench.exe" }
$exe = (Resolve-Path -LiteralPath $AfterExe).Path
# Without a frozen baseline the same executable can use the original TLS path.
$old = if ($BeforeExe) { (Resolve-Path -LiteralPath $BeforeExe).Path } else { $exe }
$platform = $env:QT_QPA_PLATFORM
$trace = $env:SR_FEEDBACK_TRACE
$video = $env:SR_BENCH_VIDEO
try {
    $env:QT_QPA_PLATFORM = 'offscreen'
    $env:SR_FEEDBACK_TRACE = '1'
    if ('fixed' -in $Modes) {
        if (!$Clip) {
            $Clip = "$out/clip.bin"
            & "$build/loss_bench.exe" generate $Clip 2> "$out/generate.log"
            if ($LASTEXITCODE) { throw "Failed to generate the clip. See $out/generate.log" }
        }
        Get-FileHash -LiteralPath $Clip | Export-Csv "$out/clip.csv"
    }
    $rows = foreach ($mode in $Modes) {
        $media = if ($mode -eq 'live') { 'marker-ready' } else { $Clip }
        [string[]]$cases = if ($Scenarios) { $Scenarios } else {
            'hd','hdslow','hdclean','hdburst'
            if ($mode -eq 'fixed') { 'three','clean' }
        }
        if ($mode -eq 'live' -and ($cases | Where-Object { $_ -notlike 'hd*' })) {
            throw 'Live markers require 1080p scenarios.'
        }
        $order = 'before','split','fec'
        foreach ($seed in $Seeds) {
            foreach ($version in $order) {
                $program = if ($version -eq 'before') { $old } else { $exe }
                $env:SR_BENCH_VIDEO = $version
                $stem = "$out/$version-$mode-$seed"
                & $program $media $seed @cases > "$stem.csv" 2> "$stem.log"
                $runs = @(Import-Csv -LiteralPath "$stem.csv")
                if ($LASTEXITCODE -or $runs.Count -ne $cases.Count) { throw "Incomplete run $stem" }
                foreach ($r in $runs) {
                    if ($r.ok -ne 1 -or $r.frames -ne 120 -or $r.acks -ne 120 -or
                        $r.proxy_n -ne 96 -or $r.issued -ne 96 -or $r.received -ne 96 -or
                        $r.unmatched -ne 0 -or $r.pending -ne 0 -or $r.send_errors -ne 0 -or
                        [int]$r.viewer_control -le 0 -or [int]$r.host_control_acks -le 0 -or
                        ($version -ne 'before' -and [int]$r.pieces -le 0) -or
                        ($version -eq 'split' -and $r.parity -ne 0) -or
                        ($mode -eq 'live' -and ($r.visible_n -ne 96 -or $r.decoded -ne 120))) {
                        throw "Missing events or wrong channel in $stem"
                    }
                    $r | Select-Object @{n='version';e={$version}}, @{n='mode';e={$mode}},
                        scenario,seed,ok,height,frames,acks,issued,received,unmatched,pending,keys,mouse,releases,
                        fallbacks,input_p50,input_p95,input_max,key_p95,mouse_p95,late_max,proxy_n,proxy_p95,
                        fps,delay_p95,gap_p95,gap_max,over150,over250,wire_bytes,send_errors,
                        host_*,viewer_*,first_ms,admit_p95,post_tx_p95,proxy_p50,warm_n,warm_p95,
                        visible_n,visible_p50,visible_p95,visible_max,decoded,decoded_fps,decoded_gap_p95,
                        pieces,parity,parity_bytes,recovered,nacks,retransmits,backups
                }
            }
            $order = $order[1],$order[2],$order[0]
        }
    }
    $rows | Export-Csv -LiteralPath "$out/fec.csv"
    Write-Output "$out/fec.csv"
} finally {
    $env:QT_QPA_PLATFORM = $platform
    $env:SR_FEEDBACK_TRACE = $trace
    $env:SR_BENCH_VIDEO = $video
}
