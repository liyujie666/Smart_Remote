# Run once for a new distribution. Never replace either half of a deployed key.
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\Signing.ps1"
if ((Test-Path -LiteralPath $keyPath) -or (Test-Path -LiteralPath $publicPath)) {
    throw 'An update key already exists. Refusing to replace it.'
}
$signer = [Security.Cryptography.RSACng]::new(3072)
try {
    Save-RemoteSigner $signer
    [IO.File]::WriteAllText($publicPath, (Get-RemotePublicHeader $signer), [Text.Encoding]::ASCII)
} finally { $signer.Dispose() }
(Get-RemoteSigner).Dispose()
Write-Host "Created public header and protected publisher key: $keyPath"
