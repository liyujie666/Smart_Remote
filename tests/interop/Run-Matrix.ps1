# Offline. Build independent, pinned releases and run each one as host and viewer.
param(
    [string]$QtRoot = 'D:\Qt\6.9.1\mingw_64',
    [string]$Tools = 'D:\Qt\Tools',
    [string]$FfmpegRoot = 'D:\ffmpeg\ffmpeg-7.1-full_build-shared',
    [string]$OpenSslBin = 'D:\MiniConda\pkgs\openssl-3.5.10-hbb43b14_0\Library\bin',
    [string]$VcRuntimeBin = 'D:\MiniConda\pkgs\vc14_runtime-14.44.35208-h4927774_12\Library\bin',
    [string]$CandidateBuild,
    [switch]$ExportOnly
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath "$PSScriptRoot\..\..").Path
$releases = [ordered]@{
    '0.10.1' = 'deeeb2eb55bd9dd1fc91a89d77f445e9d063bc05'
    '0.11.0' = 'e7aba343544cd0dd4210719ac38ce973890a9b69'
}
$run = Join-Path $root ('build-interop\' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
New-Item -ItemType Directory -Path $run | Out-Null
Write-Host "Sources, builds and logs: $run"

function Invoke-Checked([string]$Program, [string[]]$Arguments, [string]$Log) {
    & $Program @Arguments *> $Log
    $result = $LASTEXITCODE
    if ($result -ne 0) {
        Get-Content -LiteralPath $Log -Tail 45
        throw "Failed ($result): $Log"
    }
    if ($Program -like '*_tests.exe' -and
        !(Select-String -LiteralPath $Log -Quiet -Pattern '^Totals: [1-9][0-9]* passed, 0 failed, 0 skipped,')) {
        throw "Missing or incomplete QtTest result: $Log"
    }
}

function Test-Pair($HostBuild, $ViewerBuild) {
    $name = "$($HostBuild.name)-host-$($ViewerBuild.name)-viewer"
    Write-Host $name
    $log = Join-Path $run "$name.log"
    Invoke-Checked $HostBuild.exe @('--pair', $HostBuild.version, $ViewerBuild.version, $ViewerBuild.exe) $log
    Select-String -LiteralPath $log -Pattern '^(QWARN|XFAIL)' | ForEach-Object { Write-Warning $_.Line }
    Get-Content -LiteralPath $log -Tail 2
}

$save = @{}
foreach ($key in 'PATH','QT_PLUGIN_PATH','QML_IMPORT_PATH','QML2_IMPORT_PATH','QT_QPA_PLATFORM','QT_QUICK_BACKEND','QT_FORCE_STDERR_LOGGING') {
    $save[$key] = [Environment]::GetEnvironmentVariable($key)
}
try {
    $env:PATH = "$Tools\mingw1310_64\bin;$Tools\Ninja;$QtRoot\bin;$OpenSslBin;$VcRuntimeBin;$Tools\CMake_64\bin;$env:PATH"
    $env:QT_PLUGIN_PATH = "$QtRoot\plugins"
    $env:QML_IMPORT_PATH = "$QtRoot\qml"
    $env:QML2_IMPORT_PATH = $null
    $env:QT_QPA_PLATFORM = 'offscreen'
    $env:QT_QUICK_BACKEND = 'software'
    # Qt may send all test details to the debugger on Windows.
    $env:QT_FORCE_STDERR_LOGGING = '1'
    $builds = @()
    $targets = @('sr2_wire_tests')
    if (!$ExportOnly) { $targets += @('sr2_interop_tests', 'remote_tests') }
    foreach ($version in $releases.Keys) {
        $commit = $releases[$version]
        $src = "$run\src-$version"
        $out = "$run\bin-$version"
        Write-Host "Building v$version ($commit)"
        & git -C $root archive --format=zip "--output=$src.zip" $commit
        if ($LASTEXITCODE -ne 0) { throw "Missing commit $commit. Use a checkout with release history." }
        Expand-Archive -LiteralPath "$src.zip" -DestinationPath $src
        $options = @('-S', $src, '-B', $out, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
            '-DBUILD_TESTING=ON', '-DRELAY_ONLY=OFF', "-DFFMPEG_ROOT=$FfmpegRoot",
            "-DCMAKE_PREFIX_PATH=$QtRoot", "-DCMAKE_CXX_COMPILER=$Tools\mingw1310_64\bin\g++.exe",
            "-DOPENSSL_ROOT_DIR=$OpenSslBin\..", "-DOPENSSL_INCLUDE_DIR:PATH=$OpenSslBin\..\include",
            "-DCMAKE_PROJECT_SmartRemote_INCLUDE:FILEPATH=$PSScriptRoot\frozen.cmake")
        Invoke-Checked cmake $options "$run\configure-$version.log"
        if ((Get-Content -Raw -LiteralPath "$out\version.txt").Trim() -ne $version) { throw 'Version mismatch' }
        Invoke-Checked cmake (@('--build', $out, '--parallel', '6', '--target') + $targets) "$run\build-$version.log"
        $builds += @{
            name=$version; version=$version; exe="$out\interop\sr2_interop_tests.exe"
            wire="$out\interop\sr2_wire_tests.exe"; legacy="$out\remote_tests.exe"
        }
    }

    if ($CandidateBuild) {
        $dir = (Resolve-Path -LiteralPath $CandidateBuild).Path
        Invoke-Checked cmake (@('--build', $dir, '--parallel', '6', '--target') + $targets) "$run\build-candidate.log"
        $version = (Get-Content -LiteralPath "$dir\version.txt" -Raw).Trim()
        $builds += @{
            name='candidate'; version=$version; exe="$dir\sr2_interop_tests.exe"
            wire="$dir\sr2_wire_tests.exe"; legacy="$dir\remote_tests.exe"
        }
    }
    $first = $null
    foreach ($build in $builds) {
        $name = $build.name
        $sample = "$run\sr2-$name.txt"
        & $build.wire --dump | Set-Content -LiteralPath $sample -Encoding ascii
        if ($LASTEXITCODE -ne 0) { throw "Export failed for $name" }
        $actual = [IO.File]::ReadAllText($sample).Replace("`r`n","`n")
        if (!$actual.StartsWith('# SR/2:')) { throw "Unexpected fixture header: $sample" }
        if (!$first) { $first = $actual }
        if ($actual -cne $first) { throw "Different SR/2 exports: $sample" }
        if ($ExportOnly) { continue }
        if ($actual -cne [IO.File]::ReadAllText("$PSScriptRoot\sr2.txt").Replace("`r`n","`n")) {
            throw "SR/2 fixture mismatch: $sample"
        }
        Invoke-Checked $build.wire @() "$run\wire-$name.log"
        Invoke-Checked $build.legacy @('legacyHost', 'legacyViewer', 'version061OnlyNegotiatesVideo',
            'version073KeepsDesktopWithoutUpdatePackets', 'readOnlyCannotChangeDesktop',
            'rejectEarlyAndReadOnlyInput') "$run\legacy-$name.log"
        Write-Host "$name SR/2 fixture, session and legacy ALPN checks passed"
    }
    if ($ExportOnly) {
        Write-Host "Matching exports only. No fixture updated or tests run."
        return
    }
    foreach ($server in $builds) {
        foreach ($client in $builds) {
            if ($server.name -ne $client.name) { Test-Pair $server $client }
        }
    }
} finally {
    foreach ($key in $save.Keys) { [Environment]::SetEnvironmentVariable($key, $save[$key]) }
}
