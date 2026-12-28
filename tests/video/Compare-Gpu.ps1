# Run with the desktop runtime on PATH. No screen capture or display swap.
param(
    [string]$BuildDir = (Join-Path $PSScriptRoot '../../build-phase1'),
    [string]$BeforeExe,
    [ValidateRange(1,10)][int]$Pairs = 4,
    [switch]$SkipPipeline
)
$ErrorActionPreference = 'Stop'
$build = (Resolve-Path -LiteralPath $BuildDir).Path
$after = "$build/gpu_bench.exe"
$before = if ($BeforeExe) { (Resolve-Path -LiteralPath $BeforeExe).Path } else { $after }
$out = Join-Path $build ('gpu-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
New-Item -ItemType Directory -Path $out | Out-Null
$disable = 'SR_VIDEO_DISABLE_GPU_DISPLAY','SR_VIDEO_DISABLE_DXGI_DIRECT','SR_VIDEO_DISABLE_MF_DIRECT'
$settings = $disable + @('QT_QPA_PLATFORM','QSG_RHI_BACKEND','QT_QUICK_BACKEND','SR_BENCH_GPU_SYNC')
$saved = @{}
foreach ($key in $settings) { $saved[$key] = [Environment]::GetEnvironmentVariable($key) }
function Set-BenchmarkMode([string]$mode) {
    $value = if ($mode -eq 'before' -and !$BeforeExe) { '1' } else { $null }
    foreach ($key in $disable) { [Environment]::SetEnvironmentVariable($key, $value) }
}
function Invoke-GpuProbe([string]$exe, [string]$name, [string[]]$options) {
    & $exe @options > "$out/$name.csv" 2> "$out/$name.log"
    if ($LASTEXITCODE) { throw "Failed $name. See $out/$name.log" }
}
try {
    $env:QT_QPA_PLATFORM = 'windows'
    $env:QSG_RHI_BACKEND = 'd3d11'
    $env:QT_QUICK_BACKEND = $null
    Set-BenchmarkMode after
    & $after verify *> "$out/verify.log"
    if ($LASTEXITCODE) { throw "Device checks failed. See $out/verify.log" }
    Invoke-GpuProbe "$build/dxgi_bench.exe" 'dxgi' @()
    $env:SR_BENCH_GPU_SYNC = '1'
    foreach ($mode in 'before','after') {
        Set-BenchmarkMode $mode
        $exe = if ($mode -eq 'before') { $before } else { $after }
        Invoke-GpuProbe $exe "$mode-mf" @('generate',"$out/$mode.bin")
        # Always replay the same packets, including the final refinements.
        Invoke-GpuProbe $exe "$mode-rx" @('replay',"$out/before.bin","$out/$mode",'4')
    }
    Get-FileHash "$out/before.bin","$out/after.bin" | Export-Csv "$out/hashes.csv"
    Invoke-GpuProbe "$build/gpu_quality.exe" 'quality' @("$out/before","$out/after")
    $env:SR_BENCH_GPU_SYNC = $null
    if (!$SkipPipeline) {
        for ($i = 1; $i -le $Pairs; ++$i) {
            $order = if ($i % 2) { 'before','after' } else { 'after','before' }
            foreach ($mode in $order) {
                Set-BenchmarkMode $mode
                $exe = if ($mode -eq 'before') { $before } else { $after }
                Invoke-GpuProbe $exe "$mode-pipeline-$i" @('pipeline')
            }
        }
    }
    Write-Output $out
} finally {
    foreach ($key in $settings) { [Environment]::SetEnvironmentVariable($key, $saved[$key]) }
}
