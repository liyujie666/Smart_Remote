# Test-only account hosts. No desktop capture, physical input or external listener.
param(
    [ValidateSet('current','0.11.0')][string]$Version = 'current',
    [ValidateSet('auto','view','control','deny','reverse','revoke','cancel','presence','interrupt')][string]$Decision = 'auto',
    [switch]$Lan,
    [switch]$Elevated,
    [switch]$ExpectAdminPrompt,
    [ValidateRange(0,29000)][int]$DecisionDelayMs = 0,
    [ValidateRange(0,180000)][int]$ObserveAfterMs = 0,
    [ValidateRange(0,179999)][int]$DropSignalAfterMs = 0,
    [ValidateRange(0,100000)][int]$StopAfterAcks = 0,
    [switch]$Punch,
    [switch]$Recovery,
    [switch]$Sound,
    [ValidateRange(0,60000)][int]$StopAudioAfterPackets = 0,
    [switch]$SelfTest,
    [switch]$AssistTest,
    [switch]$BuildOnly,
    [switch]$NoBuild,
    [ValidateRange(1,20)][int]$Sessions = 1,
    [ValidateRange(0,65535)][int]$Port = 0,
    [string]$QtRoot = 'D:\Qt\6.9.1\mingw_64',
    [string]$Tools = 'D:\Qt\Tools',
    [string]$FfmpegRoot = 'D:\ffmpeg\ffmpeg-7.1-full_build-shared',
    [string]$OpenSslBin = 'D:\MiniConda\pkgs\openssl-3.5.10-hbb43b14_0\Library\bin',
    [string]$VcRuntimeBin = 'D:\MiniConda\pkgs\vc14_runtime-14.44.35208-h4927774_12\Library\bin'
)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path -LiteralPath "$PSScriptRoot\..\..").Path
$out = Join-Path $root "build-m3-hub-$Version"
$source = $root
$saved = @{}
foreach ($key in 'PATH','QT_PLUGIN_PATH','QT_QPA_PLATFORM','QT_FORCE_STDERR_LOGGING','SR_M4_AUDIO','SR_M4_STOP','SR_M4_PUNCH','SR_M4_RECOVERY',
        'SR_BG_ELEVATED','SR_BG_EXPECT_PROMPT','SR_BG_DELAY_MS','SR_BG_OBSERVE_MS','SR_BG_DROP_MS','SR_BG_END_AT_ACK') {
    $saved[$key] = [Environment]::GetEnvironmentVariable($key)
}
try {
    # An empty variable still counts as set to Qt. Keep consecutive fixture
    # runs independent, including PowerShell versions that preserve empty values.
    $env:SR_M4_PUNCH = $null
    $env:SR_M4_RECOVERY = $null
    $env:SR_M4_AUDIO = $null
    $env:PATH = "$Tools\mingw1310_64\bin;$Tools\Ninja;$QtRoot\bin;$OpenSslBin;$VcRuntimeBin;$Tools\CMake_64\bin;$env:PATH"
    $env:QT_PLUGIN_PATH = "$QtRoot\plugins"
    $env:QT_QPA_PLATFORM = 'offscreen'
    $env:QT_FORCE_STDERR_LOGGING = '1'
    if (!$NoBuild) {
        New-Item -ItemType Directory -Path $out -Force | Out-Null
        if ($Version -eq '0.11.0') {
            $source = Join-Path $root 'build-m3-hub-source-0.11.0'
            & git -C $root archive --format=zip "--output=$out\source.zip" e7aba343544cd0dd4210719ac38ce973890a9b69
            if ($LASTEXITCODE) { throw 'Cannot export frozen v0.11.0' }
            Expand-Archive -LiteralPath "$out\source.zip" -DestinationPath $source -Force
        }
        $options = @('-S', $source, '-B', $out, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
            '-DBUILD_TESTING=ON', '-DRELAY_ONLY=OFF', "-DFFMPEG_ROOT=$FfmpegRoot",
            "-DCMAKE_PREFIX_PATH=$QtRoot", "-DCMAKE_CXX_COMPILER=$Tools\mingw1310_64\bin\g++.exe",
            "-DOPENSSL_ROOT_DIR=$OpenSslBin\..", "-DOPENSSL_INCLUDE_DIR:PATH=$OpenSslBin\..\include",
            "-DCMAKE_PROJECT_SmartRemote_INCLUDE:FILEPATH=$PSScriptRoot\fixture.cmake")
        & cmake @options *> "$out\configure.log"
        if ($LASTEXITCODE) { Get-Content "$out\configure.log" -Tail 40; throw 'Configuration failed' }
        & cmake --build $out --parallel 6 --target sr_account_host sr_account_lan_host sr_account_udp_host *> "$out\fixture.log"
        if ($LASTEXITCODE) { Get-Content "$out\fixture.log" -Tail 40; throw 'Build failed' }
    }
    if ($BuildOnly) { return }
    if ($ExpectAdminPrompt -and !$Elevated) { throw 'ExpectAdminPrompt requires Elevated' }
    if ($Decision -eq 'presence' -and !$ObserveAfterMs) { throw 'Provide ObserveAfterMs for presence' }
    $env:SR_BG_ELEVATED = [int]$Elevated.IsPresent
    $env:SR_BG_EXPECT_PROMPT = [int]$ExpectAdminPrompt.IsPresent
    $env:SR_BG_DELAY_MS = "$DecisionDelayMs"
    $env:SR_BG_OBSERVE_MS = "$ObserveAfterMs"
    if ($DropSignalAfterMs -and ($DropSignalAfterMs -ge $ObserveAfterMs -or $SelfTest -or $AssistTest)) {
        throw 'Use the emulator and choose DropSignalAfterMs smaller than ObserveAfterMs'
    }
    if ($Decision -eq 'interrupt' -and (!$DropSignalAfterMs -or $DropSignalAfterMs -ge 30000 -or $DecisionDelayMs)) {
        throw 'For interrupt, choose a DropSignalAfterMs under 30000 and omit DecisionDelayMs'
    }
    $env:SR_BG_DROP_MS = "$DropSignalAfterMs"
    $env:SR_BG_END_AT_ACK = "$StopAfterAcks"
    if ($Recovery) {
        if ($SelfTest -or $AssistTest -or $Decision -notin 'control','view','auto') { throw 'Recovery requires the Android app and an approved session' }
        $Punch = $true
        $Sessions = 2
        $env:SR_M4_RECOVERY = '1'
    }
    if ($Punch -and $Lan) { throw 'Choose LAN or P2P' }
    if ($Punch) { $env:SR_M4_PUNCH = if ($Recovery) { '1' } else { "$Sessions" } }
    if ($Sound) { $env:SR_M4_AUDIO = '1' }
    $env:SR_M4_STOP = "$StopAudioAfterPackets"
    $exe = if ($Lan) { 'sr_account_lan_host.exe' } elseif ($Punch -and !$SelfTest -and !$AssistTest) { 'sr_account_udp_host.exe' } else { 'sr_account_host.exe' }
    if ($AssistTest -and $Decision -in 'reverse','revoke') { throw 'Reverse and revoke require a same-account call' }
    $mode = if ($AssistTest) { 'assist-test' } elseif ($SelfTest) { 'self-test' } else { 'emulator' }
    & "$out\$exe" $Decision $Sessions $Port $mode
    if ($LASTEXITCODE) { throw 'M3 account host failed' }
} finally {
    foreach ($key in $saved.Keys) {
        if ($null -eq $saved[$key]) { [Environment]::SetEnvironmentVariable($key, [NullString]::Value) }
        else { [Environment]::SetEnvironmentVariable($key, $saved[$key]) }
    }
}
