# Test-only hosts. Both use isolated profiles and listen exclusively on loopback.
param(
    [string]$QtRoot = 'D:\Qt\6.9.1\mingw_64',
    [string]$Tools = 'D:\Qt\Tools',
    [string]$FfmpegRoot = 'D:\ffmpeg\ffmpeg-7.1-full_build-shared',
    [string]$OpenSslBin = 'D:\MiniConda\pkgs\openssl-3.5.10-hbb43b14_0\Library\bin',
    [string]$VcRuntimeBin = 'D:\MiniConda\pkgs\vc14_runtime-14.44.35208-h4927774_12\Library\bin',
    [string]$ViewerBuild,
    [switch]$BuildOnly,
    [ValidateSet('deny','view','control')][string]$Android,
    [ValidateSet('0.10.1','0.11.0')][string]$Version = '0.11.0'
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath "$PSScriptRoot\..\..").Path
$releases = [ordered]@{
    '0.11.0' = 'e7aba343544cd0dd4210719ac38ce973890a9b69'
    '0.10.1' = 'deeeb2eb55bd9dd1fc91a89d77f445e9d063bc05'
}
$run = Join-Path $root 'build-m2-host'
New-Item -ItemType Directory -Path $run -Force | Out-Null
if (!$ViewerBuild) { $ViewerBuild = Join-Path $root 'build-m2-viewer' }

function Invoke-Checked([string]$Program, [string[]]$Arguments, [string]$Log) {
    & $Program @Arguments *> $Log
    if ($LASTEXITCODE -ne 0) {
        Get-Content -LiteralPath $Log -Tail 60
        throw "Failed to run $Program. See $Log"
    }
}

$save = @{}
foreach ($key in 'PATH','QT_PLUGIN_PATH','QT_QPA_PLATFORM','QT_FORCE_STDERR_LOGGING') {
    $save[$key] = [Environment]::GetEnvironmentVariable($key)
}
try {
    $env:PATH = "$Tools\mingw1310_64\bin;$Tools\Ninja;$QtRoot\bin;$OpenSslBin;$VcRuntimeBin;$Tools\CMake_64\bin;$env:PATH"
    $env:QT_PLUGIN_PATH = "$QtRoot\plugins"
    $env:QT_QPA_PLATFORM = 'offscreen'
    $env:QT_FORCE_STDERR_LOGGING = '1'
    if (!$BuildOnly -and !$Android) {
        if (!(Test-Path -LiteralPath "$ViewerBuild\CMakeCache.txt")) {
            $options = @('-S', $root, '-B', $ViewerBuild, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
                '-DSR_PRODUCT=viewer', '-DBUILD_TESTING=ON', "-DCMAKE_CXX_COMPILER=$Tools\mingw1310_64\bin\g++.exe",
                "-DOPENSSL_ROOT_DIR=$OpenSslBin\..", "-DOPENSSL_INCLUDE_DIR:PATH=$OpenSslBin\..\include")
            Invoke-Checked cmake $options "$run\configure-probe.log"
        }
        Invoke-Checked cmake @('--build', $ViewerBuild, '--parallel', '6', '--target', 'sr_viewer_probe') "$run\build-probe.log"
    }
    foreach ($v in $releases.Keys) {
        if ($Android -and $v -ne $Version) { continue }
        $commit = $releases[$v]
        $src = "$run\src-$v"
        $out = "$run\bin-$v"
        Write-Host "Compiling loopback host $v ($commit)"
        & git -C $root archive --format=zip "--output=$src.zip" $commit
        if ($LASTEXITCODE -ne 0) { throw "Missing release commit $commit" }
        Expand-Archive -LiteralPath "$src.zip" -DestinationPath $src -Force
        $options = @('-S', $src, '-B', $out, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
            '-DBUILD_TESTING=ON', '-DRELAY_ONLY=OFF', "-DFFMPEG_ROOT=$FfmpegRoot",
            "-DCMAKE_PREFIX_PATH=$QtRoot", "-DCMAKE_CXX_COMPILER=$Tools\mingw1310_64\bin\g++.exe",
            "-DOPENSSL_ROOT_DIR=$OpenSslBin\..", "-DOPENSSL_INCLUDE_DIR:PATH=$OpenSslBin\..\include",
            "-DCMAKE_PROJECT_SmartRemote_INCLUDE:FILEPATH=$PSScriptRoot\frozen.cmake")
        Invoke-Checked cmake $options "$run\configure-$v.log"
        if ((Get-Content -Raw -LiteralPath "$out\version.txt").Trim() -ne $v) { throw 'Version mismatch' }
        Invoke-Checked cmake @('--build', $out, '--parallel', '6', '--target', 'sr_lan_host') "$run\build-$v.log"
        if ($BuildOnly) { continue }
        if ($Android) {
            & "$out\sr_lan_host.exe" --android $Android
            if ($LASTEXITCODE -ne 0) { throw 'Android loopback test failed' }
        } else {
            $log = "$run\probe-$v.log"
            Invoke-Checked "$out\sr_lan_host.exe" @('--probe', "$ViewerBuild\sr_viewer_probe.exe") $log
            if (!(Select-String -LiteralPath $log -Quiet -Pattern '^Totals: [1-9][0-9]* passed, 0 failed, 0 skipped,')) {
                throw "Missing or incomplete QtTest result in $log"
            }
            Get-Content -LiteralPath $log -Tail 2
        }
    }
} finally {
    foreach ($key in $save.Keys) { [Environment]::SetEnvironmentVariable($key, $save[$key]) }
}
