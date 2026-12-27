# Local release checks. Only New-AndroidManifest needs the private update key.
. "$PSScriptRoot\Signing.ps1"

function Get-UpdateHash([string]$Path) {
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256 -ErrorAction Stop).Hash.ToLowerInvariant()
}

function Get-VerifiedManifest([string]$Path) {
    if ((Get-Item -LiteralPath $Path).Length -gt 32768) { throw 'Update manifest too large.' }
    $envelope = [IO.File]::ReadAllText($Path) | ConvertFrom-Json
    $bytes = [Convert]::FromBase64String($envelope.payload)
    $signature = [Convert]::FromBase64String($envelope.signature)
    $header = [IO.File]::ReadAllText($publicPath)
    if ($header -cnotmatch 'UpdatePublicKey\[\] = "([a-zA-Z0-9+/=]+)"') { throw 'Missing update public key.' }
    $key = [Security.Cryptography.CngKey]::Import([Convert]::FromBase64String($Matches[1]),
        [Security.Cryptography.CngKeyBlobFormat]::GenericPublicBlob)
    try { $verifier = [Security.Cryptography.RSACng]::new($key) } finally { $key.Dispose() }
    try {
        if (!$verifier.VerifyData($bytes, $signature, [Security.Cryptography.HashAlgorithmName]::SHA256,
                [Security.Cryptography.RSASignaturePadding]::Pkcs1)) { throw 'Invalid update signature.' }
    } finally { $verifier.Dispose() }
    return [Text.Encoding]::UTF8.GetString($bytes) | ConvertFrom-Json
}

function Get-AndroidPackage([string]$Apk, [string]$BuildTools) {
    if (!$BuildTools) {
        $sdk = $env:ANDROID_HOME
        if (!$sdk) { $sdk = "$env:USERPROFILE\AppData\Local\Android\Sdk" }
        $BuildTools = (Get-ChildItem -LiteralPath "$sdk\build-tools" -Directory |
            Where-Object { $_.Name -match '^\d+\.\d+\.\d+$' } |
            Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1).FullName
    }
    $badging = & "$BuildTools\aapt.exe" dump badging $Apk
    if ($LASTEXITCODE -or $badging -cmatch '^application-debuggable' -or
        $badging[0] -cnotmatch "^package: name='com\.smartremote\.lan' versionCode='([1-9][0-9]*)' versionName='([0-9]{1,5}\.[0-9]{1,5}\.[0-9]{1,5}(?:-[A-Za-z0-9][A-Za-z0-9.-]{0,31})?)'") {
        throw 'Expected a non-debuggable com.smartremote.lan APK with a valid version.'
    }
    $code = [int]$Matches[1]
    $name = $Matches[2]
    $certs = & "$BuildTools\apksigner.bat" verify --print-certs $Apk
    if ($LASTEXITCODE) { throw 'APK signature verification failed.' }
    $fingerprints = @($certs | Where-Object { $_ -match '^Signer #\d+ certificate SHA-256 digest: ' })
    if ($fingerprints.Count -ne 1 -or $fingerprints[0] -cne
        'Signer #1 certificate SHA-256 digest: bacc58ce8adaabbd94430bad32939eb77fa21ac87ed5d02f3a1e47d4a5ae930f') {
        throw 'APK must use the existing Smart Remote Android release certificate.'
    }
    $size = (Get-Item -LiteralPath $Apk).Length
    if ($size -lt 1 -or $size -gt 256MB) { throw 'Invalid APK size.' }
    return [ordered]@{ version = $name; versionCode = $code
        apk = [ordered]@{ size = $size; sha256 = Get-UpdateHash $Apk } }
}

function New-AndroidManifest([string]$Dir, [string]$Version, [int]$Code, [string]$Notes, [string]$BuildTools) {
    if (!$Notes.Trim() -or $Notes.Length -gt 2048) { throw 'Android notes must have 1 to 2048 characters.' }
    $file = "SmartRemote-Android-$Version.apk"
    $pkg = Get-AndroidPackage "$Dir\$file" $BuildTools
    if ($pkg.version -cne $Version -or $pkg.versionCode -ne $Code) { throw 'APK version mismatch.' }
    $data = [ordered]@{ format = 'SmartRemote/android/1'; version = $Version; versionCode = $Code
        notes = $Notes; apk = $pkg.apk }
    $bytes = [Text.Encoding]::UTF8.GetBytes(($data | ConvertTo-Json -Depth 4 -Compress))
    $signer = Get-RemoteSigner
    try {
        $signature = $signer.SignData($bytes, [Security.Cryptography.HashAlgorithmName]::SHA256,
            [Security.Cryptography.RSASignaturePadding]::Pkcs1)
    } finally { $signer.Dispose() }
    $envelope = [ordered]@{ payload = [Convert]::ToBase64String($bytes); signature = [Convert]::ToBase64String($signature) }
    [IO.File]::WriteAllText("$Dir\SmartRemote-Android.json", ($envelope | ConvertTo-Json), [Text.Encoding]::ASCII)
    [IO.File]::WriteAllLines("$Dir\SHA256SUMS.txt", [string[]]@("$($pkg.apk.sha256)  $file"), [Text.Encoding]::ASCII)
}

function Get-UpdateInventory([string]$Dir, [string]$Tag) {
    if ($Tag -cmatch '^v([0-9]{1,5}\.[0-9]{1,5}\.[0-9]{1,5})$') {
        $version = $Matches[1]
        $manifest = 'SmartRemote-Windows-x64.json'
        $format = 'SmartRemote/windows-x64/1'
        $assets = [ordered]@{ 'SmartRemote-Setup-x64.exe' = 'setup'; 'SmartRemote-Update-x64.exe' = 'patch' }
    } elseif ($Tag -cmatch '^android-v([0-9]{1,5}\.[0-9]{1,5}\.[0-9]{1,5}(?:-[A-Za-z0-9][A-Za-z0-9.-]{0,31})?)$') {
        $version = $Matches[1]
        $manifest = 'SmartRemote-Android.json'
        $format = 'SmartRemote/android/1'
        $assets = [ordered]@{ "SmartRemote-Android-$version.apk" = 'apk' }
    } else { throw 'Invalid release tag.' }
    $info = Get-VerifiedManifest "$Dir\$manifest"
    if ($info.format -cne $format -or $info.version -cne $version) { throw 'Wrong release manifest.' }
    $files = [ordered]@{ $manifest = Get-UpdateHash "$Dir\$manifest" }
    foreach ($file in $assets.Keys) {
        $entry = $info.($assets[$file])
        $files[$file] = Get-UpdateHash "$Dir\$file"
        if ($entry.sha256 -cne $files[$file] -or $entry.size -ne (Get-Item -LiteralPath "$Dir\$file").Length) {
            throw "Update asset does not match signed manifest: $file"
        }
    }
    return [ordered]@{ tag = $Tag; files = $files }
}
