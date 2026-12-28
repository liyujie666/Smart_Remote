# PowerShell 7. Compile the same offscreen probe against a Git snapshot and the
# working tree. Use Qt's FFmpeg DLLs, matching the desktop distribution.
param(
    [string]$Baseline = 'e7fa297857453773e1b96cf700d13f3e3d99131a',
    [string]$QtRoot = 'D:/Qt/6.9.1/mingw_64',
    [string]$FfmpegRoot = 'D:/ffmpeg/ffmpeg-7.1-full_build-shared',
    [string]$Compiler = 'D:/Qt/Tools/mingw1310_64/bin/g++.exe',
    [switch]$AfterFirst
)
$ErrorActionPreference = 'Stop'
if ($env:SR_VIDEO_DISABLE_RETUNE -eq '1' -or $env:SR_VIDEO_DISABLE_HRD -eq '1') {
    throw 'Clear SR_VIDEO_DISABLE_RETUNE and SR_VIDEO_DISABLE_HRD for the default comparison'
}
$root = (Resolve-Path "$PSScriptRoot/../..").Path
$outDir = Join-Path $root ('build-video-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
$original = Join-Path $outDir 'before'
New-Item -ItemType Directory -Path $original | Out-Null
$oldPath = $env:Path
$oldFonts = $env:QT_QPA_FONTDIR
$oldPlatform = $env:QT_QPA_PLATFORM
try {
    $env:Path = "$(Split-Path -Parent $Compiler);$QtRoot/bin;$FfmpegRoot/bin;$oldPath"
    $env:QT_QPA_PLATFORM = 'offscreen'
    $env:QT_QPA_FONTDIR = "$env:WINDIR/Fonts"
    & git -C $root archive --format=zip "--output=$outDir/source.zip" $Baseline -- src sdk/wire/include
    if ($LASTEXITCODE) { throw 'Cannot export baseline sources' }
    Expand-Archive -LiteralPath "$outDir/source.zip" -DestinationPath $original
    $order = if ($AfterFirst) { 'after','before' } else { 'before','after' }
    foreach ($id in $order) {
        $tree = if ($id -eq 'before') { $original } else { $root }
        $gpu = @(if (Test-Path "$tree/src/gpuvideo.cpp") { "$tree/src/gpuvideo.cpp" })
        & $Compiler -std=c++20 -DNDEBUG -O2 -DNOMINMAX -DWIN32_LEAN_AND_MEAN -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00 `
            "-I$tree/src" "-I$tree/sdk/wire/include" "-I$QtRoot/include" "-I$QtRoot/include/QtCore" `
            "-I$QtRoot/include/QtGui" "-I$FfmpegRoot/include" "$PSScriptRoot/bench.cpp" `
            "$tree/src/video.cpp" "$tree/src/codec.cpp" "$tree/src/mfencoder.cpp" @gpu `
            "-L$QtRoot/lib" "-L$FfmpegRoot/lib" -lavcodec -lavutil -lswscale -lQt6Gui -lQt6Core `
            -lole32 -luuid -lmfuuid -lstrmiids -o "$outDir/$id.exe"
        if ($LASTEXITCODE) { throw "Build failed for $id" }
        & "$outDir/$id.exe" > "$outDir/$id.csv" 2> "$outDir/$id.log"
        $code = $LASTEXITCODE
        $rows = @(Import-Csv -LiteralPath "$outDir/$id.csv")
        if ($code -or $rows.Count -ne 30) {
            throw "Incomplete codec run for $id. Check the font, H.264 support and $outDir/$id.log"
        }
        if (@($rows | Where-Object { $_.backend -match 'CPU' }).Count -ne 12) {
            throw "Hardware encoding unavailable or changed during $id. Check $outDir/$id.csv"
        }
        Write-Output "$outDir/$id.csv"
    }
} finally {
    $env:Path = $oldPath
    $env:QT_QPA_FONTDIR = $oldFonts
    $env:QT_QPA_PLATFORM = $oldPlatform
}
