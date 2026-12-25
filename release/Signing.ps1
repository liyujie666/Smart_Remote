# Signing is separate from the client's TLS credentials and from Authenticode.
Add-Type -AssemblyName System.Security
$keyPath = Join-Path $env:USERPROFILE '.smartremote-release\update.key.dpapi'
$publicPath = Join-Path $PSScriptRoot '..\src\updatekey.h'

function Get-RemotePublicHeader([Security.Cryptography.RSACng]$Signer) {
    $public = $Signer.Key.Export([Security.Cryptography.CngKeyBlobFormat]::GenericPublicBlob)
    return '#pragma once' + "`n" + 'inline constexpr char UpdatePublicKey[] = "' +
        [Convert]::ToBase64String($public) + '";' + "`n"
}

function Get-RemoteSigner {
    if (!(Test-Path -LiteralPath $keyPath -PathType Leaf)) {
        throw "Missing publisher key: $keyPath. Do not generate another key for existing clients."
    }
    $raw = [Security.Cryptography.ProtectedData]::Unprotect([IO.File]::ReadAllBytes($keyPath), $null, 'CurrentUser')
    try {
        $key = [Security.Cryptography.CngKey]::Import($raw, [Security.Cryptography.CngKeyBlobFormat]::GenericPrivateBlob)
        try { $signer = [Security.Cryptography.RSACng]::new($key) } finally { $key.Dispose() }
    } finally { [Array]::Clear($raw, 0, $raw.Length) }
    $expected = [IO.File]::ReadAllText($publicPath).Replace("`r`n", "`n").Trim()
    if ((Get-RemotePublicHeader $signer).Trim() -cne $expected) {
        $signer.Dispose()
        throw 'Publisher key does not match the public key compiled into Smart Remote.'
    }
    return $signer
}

function Save-RemoteSigner([Security.Cryptography.RSACng]$Signer) {
    $raw = $Signer.Key.Export([Security.Cryptography.CngKeyBlobFormat]::GenericPrivateBlob)
    try { $protected = [Security.Cryptography.ProtectedData]::Protect($raw, $null, 'CurrentUser') }
    finally { [Array]::Clear($raw, 0, $raw.Length) }
    [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($keyPath)) | Out-Null
    $stream = [IO.File]::Open($keyPath, [IO.FileMode]::CreateNew)
    try { $stream.Write($protected, 0, $protected.Length) } finally { $stream.Dispose() }
}
