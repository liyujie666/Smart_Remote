param(
    [Parameter(Mandatory)][string]$ClientDir,
    [Parameter(Mandatory)][string]$OutputDir,
    [Parameter(Mandatory)][string]$MakeNsis
)

$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\Signing.ps1"
$ClientDir = (Resolve-Path -LiteralPath $ClientDir).Path
$OutputDir = (Resolve-Path -LiteralPath $OutputDir).Path
if (!(Test-Path -LiteralPath $MakeNsis -PathType Leaf)) { throw 'Missing makensis.exe. See release/README.md.' }
$MakeNsis = (Resolve-Path -LiteralPath $MakeNsis).Path
$stage = Join-Path (Split-Path -Parent $ClientDir) ('installer-' + [Guid]::NewGuid().ToString('N').Substring(0, 8))
$payload = Join-Path $stage 'client-installer'
$cleanup = Join-Path $stage 'remove-files.nsh'
$exe = Join-Path $ClientDir 'SmartRemote.exe'
$version = (Get-Item -LiteralPath $exe).VersionInfo.ProductVersion
if ($version -cnotmatch '^(0|[1-9][0-9]{0,4})(\.(0|[1-9][0-9]{0,4})){2}$' -or
        $version -cne (Get-Content -LiteralPath "$PSScriptRoot\..\build\version.txt" -Raw).Trim()) {
    throw "Invalid or inconsistent version: $version"
}
$notes = [IO.File]::ReadAllText("$PSScriptRoot\notes.md").Trim()
if (!$notes -or $notes.Length -gt 2048) { throw 'Release notes must contain 1 to 2048 characters.' }
New-Item -ItemType Directory -Path $payload | Out-Null
# Only the fresh client runtime, not the relay, source, launch scripts or developer files.
Get-ChildItem -LiteralPath $ClientDir | Where-Object {
    ($_.PSIsContainer -and $_.Name -notin @('docs','sqldrivers')) -or
        ($_.Extension -eq '.dll' -and $_.Name -ne 'Qt6Sql.dll') -or
        $_.Name -in @('SmartRemote.exe','SmartRemoteDesktopAgent.exe','qt.conf','THIRD_PARTY.md')
} | Copy-Item -Destination $payload -Recurse
if (!(Test-Path -LiteralPath "$payload\SmartRemoteDesktopAgent.exe" -PathType Leaf)) {
    throw 'Missing desktop agent in client installer payload'
}
$nsisDir = Split-Path -Parent $MakeNsis
if ((Split-Path $nsisDir -Leaf) -eq 'Bin') { $nsisDir = Split-Path $nsisDir -Parent }
Copy-Item -LiteralPath "$nsisDir\COPYING" -Destination "$payload\licenses\NSIS.txt"
# A separate icon gives the shell a new cache key. Include it in the runtime
# fingerprint so older installations also receive the new shortcuts and uninstaller.
Copy-Item -LiteralPath "$PSScriptRoot\..\src\remote.ico" -Destination "$payload\SmartRemote-pair.ico"

# A patch can replace the EXE across multiple versions only when every other file matches.
# The desktop agent is part of the runtime fingerprint and generated uninstall list.
[string[]]$files = Get-ChildItem -LiteralPath $payload -File -Recurse |
    ForEach-Object { $_.FullName.Substring($payload.Length + 1) }
[Array]::Sort($files, [StringComparer]::Ordinal)
$lines = foreach ($relative in $files) {
    if ($relative -eq 'SmartRemote.exe') { continue }
    $hash = (Get-FileHash -LiteralPath "$payload\$relative" -Algorithm SHA256).Hash
    "$hash  $relative"
}
$sha = [Security.Cryptography.SHA256]::Create()
try {
    $bytes = [Text.Encoding]::UTF8.GetBytes([String]::Join([char]10, [string[]]$lines))
    $runtime = ([BitConverter]::ToString($sha.ComputeHash($bytes))).Replace('-', '').ToLowerInvariant()
} finally { $sha.Dispose() }
[IO.File]::WriteAllText("$payload\runtime.id", $runtime, [Text.Encoding]::ASCII)
$files += 'runtime.id'
$remove = foreach ($relative in $files) {
    'Delete "$Clean\' + $relative.Replace('$', '$$') + '"'
}
$remove += Get-ChildItem -LiteralPath $payload -Directory -Recurse |
    Sort-Object { $_.FullName.Length } -Descending |
    ForEach-Object { 'RMDir "$Clean\' + $_.FullName.Substring($payload.Length + 1).Replace('$', '$$') + '"' }
[IO.File]::WriteAllLines($cleanup, [string[]]$remove, [Text.UTF8Encoding]::new($true))

function New-RemoteInstaller([string]$Name, [switch]$Patch) {
    $output = Join-Path $stage $Name
    $arguments = @('/V2','/INPUTCHARSET','UTF8',"/DVersion=$version","/DPayload=$payload",
        "/DOutput=$output","/DCleanup=$cleanup","/DRuntime=$runtime")
    if ($Patch) { $arguments += '/DPatch' }
    & $MakeNsis @arguments "$PSScriptRoot\SmartRemote.nsi" | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "NSIS failed: $Name" }
    $size = (Get-Item -LiteralPath $output).Length
    if ($size -lt 1 -or $size -gt 256MB) { throw "Invalid package size: $Name" }
    return [ordered]@{ size = $size; sha256 = (Get-FileHash -LiteralPath $output -Algorithm SHA256).Hash.ToLowerInvariant() }
}

$full = 'SmartRemote-Setup-x64.exe'
$patch = 'SmartRemote-Update-x64.exe'
$manifest = 'SmartRemote-Windows-x64.json'
$signer = Get-RemoteSigner
try {
    $release = [ordered]@{
        format = 'SmartRemote/windows-x64/1'
        version = $version
        notes = $notes
        runtime = $runtime
        setup = New-RemoteInstaller $full
        patch = New-RemoteInstaller $patch -Patch
    }
    $bytes = [Text.Encoding]::UTF8.GetBytes(($release | ConvertTo-Json -Depth 4 -Compress))
    $signature = $signer.SignData($bytes, [Security.Cryptography.HashAlgorithmName]::SHA256,
        [Security.Cryptography.RSASignaturePadding]::Pkcs1)
    $envelope = [ordered]@{ payload = [Convert]::ToBase64String($bytes); signature = [Convert]::ToBase64String($signature) }
    [IO.File]::WriteAllText("$stage\$manifest", ($envelope | ConvertTo-Json), [Text.Encoding]::ASCII)
} finally { $signer.Dispose() }

foreach ($name in @($full, $patch, $manifest)) {
    Copy-Item -LiteralPath "$stage\$name" -Destination $OutputDir -Force
    Write-Host "v$version  $OutputDir\$name"
}
