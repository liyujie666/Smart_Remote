# PowerShell 7, Qt, MinGW and the desktop FFmpeg runtime on PATH.
# The same benchmark linked to the earlier transport may be supplied with -BeforeExe.
param(
    [string]$BuildDir = (Join-Path $PSScriptRoot '../../build-phase1'),
    [string]$BeforeExe,
    [string]$Clip,
    [int[]]$Seeds = @(733,1729,5963),
    [ValidateSet('clean','jitter','one','three','burst','long','hd','pause','pause3')]
    [string[]]$Scenarios,
    [string]$AfterExe
)
$ErrorActionPreference = 'Stop'
$build = (Resolve-Path -LiteralPath $BuildDir).Path
$out = Join-Path $build ('loss-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
New-Item -ItemType Directory -Path $out | Out-Null
$after = "$build/loss_bench.exe"
if ($AfterExe) { $after = (Resolve-Path -LiteralPath $AfterExe).Path }
$executables = @{after=$after}
if ($BeforeExe) { $executables.before = (Resolve-Path -LiteralPath $BeforeExe).Path }
$platform = $env:QT_QPA_PLATFORM
try {
    $env:QT_QPA_PLATFORM = 'offscreen'
    if (!$Clip) {
        $Clip = "$out/clip.bin"
        & $after generate $Clip 2> "$out/generate.log"
        if ($LASTEXITCODE) { throw "Cannot generate reference pictures. Check $out/generate.log" }
    }
    Get-FileHash -LiteralPath $Clip | Export-Csv "$out/clip.csv"
    $rows = foreach ($i in 0..($Seeds.Count-1)) {
        $seed = $Seeds[$i]
        $cases = 'clean','jitter','one','three','burst','hd','pause','pause3'
        if (!$i) { $cases = 'clean','jitter','one','three','burst','long','hd','pause','pause3' }
        if ($Scenarios) { $cases = $Scenarios }
        $order = if ($i % 2) { 'after','before' } else { 'before','after' }
        foreach ($version in $order) {
            $exe = $executables[$version]
            if (!$exe) { continue }
            $stem = "$out/$version-$seed"
            & $exe $Clip $seed @cases > "$stem.csv" 2> "$stem.log"
            $result = @(Import-Csv -LiteralPath "$stem.csv")
            if ($LASTEXITCODE -or $result.Count -ne $cases.Count -or
                @($result | Where-Object { $_.ok -ne 1 -or $_.frames -ne 120 -or
                    $_.acks -ne 120 -or $_.echoes -ne 40 -or $_.send_errors -ne 0 }).Count) {
                throw "Incomplete transport run. Check $stem.csv and $stem.log"
            }
            $result | Select-Object @{Name='version';Expression={$version}}, *
        }
    }
    $rows | Export-Csv -LiteralPath "$out/loss.csv"
    Write-Output "$out/loss.csv"
} finally {
    $env:QT_QPA_PLATFORM = $platform
}
