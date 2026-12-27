param(
    [Parameter(Mandatory)][string]$Desktop,
    [ValidateSet('h264', 'jpeg')][string]$Codec = 'h264',
    [ValidateRange(1,100)][int]$Rounds = 20,
    [ValidateRange(2,120)][int]$Frames = 30,
    [switch]$BuildOnly
)
$ErrorActionPreference = 'Stop'
$desktopPath = (Resolve-Path -LiteralPath $Desktop).Path
$out = Join-Path (Resolve-Path "$PSScriptRoot/../../..").Path ("build-m5-bench-" + (Split-Path $desktopPath -Leaf))
$cache = @{}
foreach ($line in (Get-Content -LiteralPath "$desktopPath/CMakeCache.txt")) {
    if ($line -match '^([a-zA-Z0-9_]+):[^=]+=(.*)$') { $cache[$Matches[1]] = $Matches[2] }
}
$compiler = Split-Path $cache.CMAKE_CXX_COMPILER
$qt = (Resolve-Path "$($cache.Qt6_DIR)/../../..").Path
$oldPath = $env:PATH
$oldPlugins = $env:QT_PLUGIN_PATH
try {
    $env:PATH = "$compiler;$qt/bin;$($cache.OPENSSL_ROOT_DIR)/bin;$($cache.FFMPEG_ROOT)/bin;$oldPath"
    $env:QT_PLUGIN_PATH = "$qt/plugins"
    & cmake -S $PSScriptRoot -B $out -G Ninja "-DCMAKE_MAKE_PROGRAM=$($cache.CMAKE_MAKE_PROGRAM)" "-DDESKTOP:PATH=$desktopPath" -DCMAKE_BUILD_TYPE=Release
    if ($LASTEXITCODE) { throw 'Benchmark configure failed' }
    & cmake --build $out --target media_bench --parallel 1
    if ($LASTEXITCODE) { throw 'Benchmark link failed' }
    if (!$BuildOnly) {
        Push-Location -LiteralPath $out
        try {
            & "$out/media_bench.exe" $Codec $Rounds $Frames
            if ($LASTEXITCODE) { throw "Benchmark failed ($LASTEXITCODE)" }
        } finally { Pop-Location }
    }
} finally {
    $env:PATH = $oldPath
    $env:QT_PLUGIN_PATH = $oldPlugins
}
