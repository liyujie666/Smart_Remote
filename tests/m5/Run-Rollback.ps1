#requires -Version 7.2
# Offline. Preserve M4 and M5 as distinct binaries, even if both report the same version.
param(
    [string]$M4Build = "$PSScriptRoot\..\..\build-m5-before",
    [string]$M5Build = "$PSScriptRoot\..\..\build-m5",
    [string]$QtRoot = 'D:\Qt\6.9.1\mingw_64',
    [string]$Tools = 'D:\Qt\Tools',
    [string]$FfmpegRoot = 'D:\ffmpeg\ffmpeg-7.1-full_build-shared',
    [string]$OpenSslBin = 'D:\MiniConda\pkgs\openssl-3.5.10-hbb43b14_0\Library\bin',
    [string]$VcRuntimeBin = 'D:\MiniConda\pkgs\vc14_runtime-14.44.35208-h4927774_12\Library\bin',
    [switch]$PrepareOnly,
    [string]$Prepared
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath "$PSScriptRoot\..\..").Path
$interop = "$root\tests\interop"
$releases = [ordered]@{
    '0.10.1' = 'deeeb2eb55bd9dd1fc91a89d77f445e9d063bc05'
    '0.11.0' = 'e7aba343544cd0dd4210719ac38ce973890a9b69'
    '0.12.0' = 'ac9d384c32b14a5cdfc23bc9c3a306685e47cd66'
}
$run = Join-Path $root ('build-m5-matrix-' + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
New-Item -ItemType Directory -Path $run | Out-Null
Write-Host "Logs: $run"
$frozen = $run
if ($Prepared) {
    $frozen = (Resolve-Path -LiteralPath $Prepared).Path
    if ((Split-Path $frozen) -ne $root -or (Split-Path -Leaf $frozen) -notmatch '^build-m5-matrix-\d{8}-\d{6}-\d{3}$') {
        throw 'Pass the build-m5-matrix-* folder from a previous run.'
    }
}

function Invoke-Checked([string]$Program, [string[]]$Arguments, [string]$Log) {
    & $Program @Arguments *> $Log
    if ($LASTEXITCODE -ne 0) {
        Get-Content -LiteralPath $Log -Tail 35
        throw "$Program failed. See $Log"
    }
}

function Get-Peer([string]$Name, [string]$Directory, [bool]$Release) {
    $dir = (Resolve-Path -LiteralPath $Directory).Path
    $version = (Get-Content -Raw -LiteralPath "$dir\version.txt").Trim()
    if ($Release -and $version -ne $Name) { throw "$Name version mismatch" }
    if (!$Release) {
        # A different test harness alone could change the exe hash. Verify which
        # role libraries the desktop under test was actually linked against.
        $target = (Select-String -LiteralPath "$dir\build.ninja" -Pattern '^build sr2_interop_tests\.exe: .*_Release ').Line
        if (!$target -or !$target.Contains('libsr_session.a')) { throw "$Name requires a Release desktop build" }
        foreach ($library in 'libsr_viewer_role.a','libsr_host.a') {
            if ($target.Contains($library) -ne ($Name -eq 'M5')) {
                throw "$Name has unexpected role linkage for $library"
            }
        }
    }
    $bin = if ($Release) { "$dir\interop" } else { $dir }
    $exe = "$bin\sr2_interop_tests.exe"
    return [pscustomobject]@{
        name = $Name
        version = $version
        frozen = $Release
        exe = $exe
        hash = (Get-FileHash -LiteralPath $exe).Hash
        wire = "$bin\sr2_wire_tests.exe"
        legacy = "$dir\remote_tests.exe"
    }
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
    $env:QT_FORCE_STDERR_LOGGING = '1'

    $peers = @()
    foreach ($version in $releases.Keys) {
        $commit = $releases[$version]
        $src = "$frozen\src-$version"
        $out = "$frozen\bin-$version"
        Write-Host "Frozen release v$version ($commit)"
        if (!$Prepared) {
            & git -C $root archive --format=zip "--output=$src.zip" $commit
            if ($LASTEXITCODE -ne 0) { throw "Missing release commit $commit" }
            Expand-Archive -LiteralPath "$src.zip" -DestinationPath $src
            Set-Content -LiteralPath "$src.commit" -Value $commit
        } elseif ((Get-Content -Raw -LiteralPath "$src.commit").Trim() -ne $commit) {
            throw "Prepared sources do not match $commit"
        }
        $options = @('-S', $src, '-B', $out, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
            '-DBUILD_TESTING=ON', '-DRELAY_ONLY=OFF', "-DFFMPEG_ROOT=$FfmpegRoot",
            "-DCMAKE_PREFIX_PATH=$QtRoot", "-DCMAKE_CXX_COMPILER=$Tools\mingw1310_64\bin\g++.exe",
            "-DOPENSSL_ROOT_DIR=$OpenSslBin\..", "-DOPENSSL_INCLUDE_DIR:PATH=$OpenSslBin\..\include",
            "-DCMAKE_PROJECT_SmartRemote_INCLUDE:FILEPATH=$interop\frozen.cmake")
        Invoke-Checked cmake $options "$run\configure-$version.log"
        Invoke-Checked cmake @('--build', $out, '--parallel', '3', '--target',
            'sr2_interop_tests', 'sr2_wire_tests', 'remote_tests') "$run\build-$version.log"
        $peers += Get-Peer $version $out $true
    }
    if ($PrepareOnly) {
        Write-Host "Frozen targets ready in $frozen. No tests run."
        return
    }
    # Do not rebuild the rollback tree against the current sources.
    $peers += Get-Peer 'M4' $M4Build $false
    $candidate = Get-Peer 'M5' $M5Build $false
    $all = $peers + @($candidate)
    if (($all.hash | Sort-Object -Unique).Count -ne $all.Count) {
        throw 'Identical binaries cannot establish an upgrade or rollback.'
    }
    $all | Export-Csv -LiteralPath "$run\builds.csv"
    $fixture = [IO.File]::ReadAllText("$interop\sr2.txt").Replace([Environment]::NewLine, [string][char]10)
    $legacy = @('legacyHost', 'legacyViewer', 'version061OnlyNegotiatesVideo',
        'version073KeepsDesktopWithoutUpdatePackets', 'readOnlyCannotChangeDesktop',
        'rejectEarlyAndReadOnlyInput')
    foreach ($build in $all) {
        $name = $build.name
        $sample = "$run\sr2-$name.txt"
        & $build.wire --dump | Set-Content -LiteralPath $sample -Encoding ascii
        if ($LASTEXITCODE -ne 0 -or
            [IO.File]::ReadAllText($sample).Replace([Environment]::NewLine, [string][char]10) -cne $fixture) {
            throw "SR/2 mismatch for $name"
        }
        Invoke-Checked $build.wire @() "$run\wire-$name.log"
        Invoke-Checked $build.legacy $legacy "$run\legacy-$name.log"
        foreach ($suite in 'wire','legacy') {
            $expected = if ($suite -eq 'wire') { 120 } else { 8 }
            $log = "$run\$suite-$name.log"
            if (!(Select-String -LiteralPath $log -Quiet -Pattern "^Totals: $expected passed, 0 failed, 0 skipped, 0 blacklisted,")) {
                throw "Incomplete $suite verification for $name. See $log"
            }
        }
        Write-Host "$name SR/2 and legacy checks passed"
    }

    $pairs = foreach ($peer in $peers) {
        [pscustomobject]@{ server = $candidate; client = $peer }
        [pscustomobject]@{ server = $peer; client = $candidate }
    }
    $runs = $pairs | ForEach-Object -ThrottleLimit 3 -Parallel {
        $server = $_.server
        $client = $_.client
        $name = "$($server.name)-host-$($client.name)-viewer"
        Write-Host $name
        $log = "$using:run\$name.log"
        & $server.exe --pair $server.version $client.version $client.exe *> $log
        [pscustomobject]@{
            name = $name; log = $log; code = $LASTEXITCODE; frozen = $server.frozen
            hostVersion = $server.version; viewerVersion = $client.version
        }
    }
    if (@($runs).Count -ne 8) { throw 'Incomplete upgrade and rollback matrix' }
    $required = @('initTestCase()', 'manual(deny)', 'manual(view)', 'manual(view-audio)',
        'manual(control)', 'manual(control-audio)', 'routes(same-lan)', 'routes(same-punch)',
        'routes(same-relay)', 'routes(assist-lan)', 'routes(assist-punch)', 'routes(assist-relay)',
        'trustAndAssistance()', 'profileMigration(trusted)', 'profileMigration(revoked)',
        'revokeAndReopen()', 'cleanupTestCase()')
    $failed = @()
    foreach ($pair in ($runs | Sort-Object name)) {
        $lines = Get-Content -LiteralPath $pair.log
        $checks = $required
        if (!$pair.frozen) { $checks += 'profileMigration(revoked-with-other-grant)' }
        $passed = @($lines -cmatch '^PASS\s+: InteropTests::' -creplace '^PASS\s+: InteropTests::','')
        $missing = @($checks | Where-Object { $_ -cnotin $passed })
        $renewals = @($lines -cmatch 'Reopened profile requires confirmation$').Count
        $expected = if ($pair.frozen) { 1 } else { 4 }
        $summary = $lines -match "^Totals: $($checks.Count) passed, 0 failed, 0 skipped, 0 blacklisted,"
        $identity = "Host / Hub $($pair.hostVersion) Viewer $($pair.viewerVersion)"
        if ($pair.code -ne 0 -or !$summary -or $missing.Count -or $passed.Count -ne $checks.Count -or
            $renewals -ne $expected -or !($lines -like "*$identity") -or
            ($lines -match '^(XFAIL|XPASS|FAIL!|SKIP|QFATAL)|without a prompt')) {
            $failed += $pair.name
            Write-Warning "$($pair.name) exit=$($pair.code), missing=$missing, confirmations=$renewals/$expected"
            $lines -match '^(FAIL!|Totals:|QFATAL|SKIP|XFAIL)' | Write-Host
        } else {
            Write-Host "$($pair.name) $summary confirmations=$renewals"
        }
        $lines -match '^QWARN' | ForEach-Object { Write-Warning $_ }
    }
    foreach ($build in $all) {
        if ((Get-FileHash -LiteralPath $build.exe).Hash -ne $build.hash) {
            throw "Binary changed during tests: $($build.exe)"
        }
    }
    if ($failed.Count) { throw "Failed pairs: $failed. See $run" }
    Write-Host 'All eight directions verified, including M5 profile rollback to M4.'
} finally {
    foreach ($key in $save.Keys) { [Environment]::SetEnvironmentVariable($key, $save[$key]) }
}
