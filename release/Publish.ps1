param(
    [switch]$Publish,
    [switch]$RecordBuild,
    [ValidateSet('Windows','Android')][string]$Platform = 'Windows',
    [ValidatePattern('^[A-Za-z0-9][A-Za-z0-9_.-]*$')][string]$SshHost = 'aliyun',
    [string]$AndroidBuildTools,
    [string]$PackageDir = (Join-Path $PSScriptRoot '..\dist')
)

# No network writes unless -Publish is explicitly requested.
$ErrorActionPreference = 'Stop'
$repo = 'liyujie666/Smart_Remote'
$dir = (Resolve-Path -LiteralPath $PackageDir).Path
. "$PSScriptRoot\UpdateAssets.ps1"
. "$PSScriptRoot\UpdateMirror.ps1"
. "$PSScriptRoot\GitHubRelease.ps1"
$android = $Platform -eq 'Android'
if ($Publish -and $RecordBuild) { throw 'Recording a build and publishing are separate steps.' }
Push-Location "$PSScriptRoot\.."
try {
    $commit = git rev-parse HEAD
    if ($LASTEXITCODE -ne 0) { throw 'Run inside a Git checkout.' }
    $dirty = git status --porcelain
    if ($LASTEXITCODE -ne 0 -or $dirty) {
        if ($RecordBuild) {
            Write-Warning 'Local test build only. Commit the changes and rebuild before publishing.'
            return
        }
        throw 'Commit changes and build from a clean working tree before publishing.'
    }
    if ($android) {
        $receipt = Join-Path $dir 'android-build.json'
        $gradle = Get-Content -LiteralPath 'apps\android\app\build.gradle.kts' -Raw
        if ($gradle -cnotmatch '(?m)^\s*versionName\s*=\s*"([0-9][0-9A-Za-z.-]*)"') { throw 'Missing versionName.' }
        $version = $Matches[1]
        if ($gradle -cnotmatch '(?m)^\s*versionCode\s*=\s*([0-9]+)\s*$') { throw 'Missing versionCode.' }
        $code = [int]$Matches[1]
        $tag = "android-v$version"
        $apk = "SmartRemote-Android-$version.apk"
        $names = @($apk, 'SmartRemote-Android.json', 'SHA256SUMS.txt')
        $notes = [IO.File]::ReadAllText("$PSScriptRoot\android-notes.md").Trim()
        if ($RecordBuild) { New-AndroidManifest $dir $version $code $notes $AndroidBuildTools }
        $info = Get-VerifiedManifest "$dir\SmartRemote-Android.json"
        if ($info.versionCode -ne $code -or $info.notes -cne $notes) { throw 'Re-record this Android build.' }
    } else {
        $receipt = Join-Path $dir 'release-build.json'
        $cmake = Get-Content -LiteralPath 'CMakeLists.txt' -Raw
        if ($cmake -cnotmatch 'project\(SmartRemote VERSION (\d+\.\d+\.\d+) ') { throw 'Missing project version.' }
        $version = $Matches[1]
        $tag = "v$version"
        $names = @('SmartRemote-Setup-x64.exe','SmartRemote-Update-x64.exe','SmartRemote-Windows-x64.json',
                   'SmartRemote-Windows-x64.zip','SmartRemoteRelay-Windows-x64.zip','SmartRemote-Source.zip')
        if ($RecordBuild) {
            # Export only committed source. No ignored files or signing keys.
            git archive --format=zip --output="$dir\SmartRemote-Source.zip" HEAD
            if ($LASTEXITCODE -ne 0) { throw 'Cannot export tracked source files.' }
        }
    }
    $inventory = Get-UpdateInventory $dir $tag
    $files = [ordered]@{}
    foreach ($name in $names) {
        $files[$name] = (Get-FileHash -LiteralPath "$dir\$name" -Algorithm SHA256).Hash
    }
    $record = [ordered]@{ version = $version; commit = $commit; files = $files } | ConvertTo-Json -Depth 4
    if ($RecordBuild) {
        [IO.File]::WriteAllText($receipt, $record, [Text.Encoding]::ASCII)
        Write-Host "Verified release build for $tag at $commit"
        return
    }
    $saved = [IO.File]::ReadAllText($receipt) | ConvertFrom-Json
    if ($saved.version -cne $version -or $saved.commit -cne $commit) { throw 'Rebuild and record this version from the current commit.' }
    foreach ($name in $names) {
        if ($saved.files.$name -cne $files[$name]) { throw "Changed release asset: $name" }
        Write-Host "$name  $($files[$name])"
    }
    Write-Host "$repo $tag $commit"
    if (!$Publish) {
        Write-Host "Preview only. -Publish synchronizes GitHub and $mirrorBase via $SshHost."
        Write-Host "Update assets: $($inventory.files.Keys -join ', ')"
        return
    }
    if ($android) {
        $notes = [IO.File]::ReadAllText("$PSScriptRoot\android-template.md").Replace('{tag}', $tag).
            Replace('{apk}', $apk).Replace('{notes}', $notes).Replace('{sha256}', $files[$apk])
    } else {
        $notes = [IO.File]::ReadAllText("$PSScriptRoot\release-template.md").Replace('{tag}', $tag).
            Replace('{notes}', [IO.File]::ReadAllText("$PSScriptRoot\notes.md").Trim()).
            Replace('{sha256}', $files['SmartRemote-Setup-x64.exe'])
    }
    $notesPath = Join-Path $dir 'release-notes.md'
    [IO.File]::WriteAllText($notesPath, $notes, [Text.UTF8Encoding]::new($false))
    # Windows PowerShell otherwise decodes gh's UTF-8 release body in the console code page.
    $encoding = [Console]::OutputEncoding
    try {
        [Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
        Publish-RemoteRelease -Repo $repo -Tag $tag -Commit $commit -Dir $dir -Files $files -NotesPath $notesPath -SshHost $SshHost
    } finally { [Console]::OutputEncoding = $encoding }
} finally { Pop-Location }
