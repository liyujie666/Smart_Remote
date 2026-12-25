param(
    [switch]$Publish,
    [switch]$RecordBuild,
    [string]$PackageDir = (Join-Path $PSScriptRoot '..\dist')
)

# No network writes unless -Publish is explicitly requested.
$ErrorActionPreference = 'Stop'
$repo = 'liyujie666/Smart_Remote'
$dir = (Resolve-Path -LiteralPath $PackageDir).Path
$receipt = Join-Path $dir 'release-build.json'
$names = @('SmartRemote-Setup-x64.exe','SmartRemote-Update-x64.exe','SmartRemote-Windows-x64.json',
           'SmartRemote-Windows-x64.zip','SmartRemoteRelay-Windows-x64.zip','SmartRemote-Source.zip')
$assets = @($names | ForEach-Object { Join-Path $dir $_ })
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
    $version = (Get-Content -LiteralPath 'build\version.txt' -Raw).Trim()
    $tag = "v$version"
    if ($RecordBuild) {
        # Git export includes only committed source, never the local signing key or ignored files.
        git archive --format=zip --output="$dir\SmartRemote-Source.zip" HEAD
        if ($LASTEXITCODE -ne 0) { throw 'Cannot export tracked source files.' }
    }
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
    if ($saved.version -cne $version -or $saved.commit -cne $commit) { throw 'Rebuild with build.ps1 -Installer.' }
    foreach ($name in $names) {
        if ($saved.files.$name -cne $files[$name]) { throw "Changed release asset: $name" }
        Write-Host "$name  $($files[$name])"
    }
    Write-Host "$repo $tag $commit"
    if (!$Publish) {
        Write-Host 'Preview only. Use -Publish to create the GitHub release.'
        return
    }
    $remote = gh api "repos/$repo/commits/main" --jq '.sha'
    if ($LASTEXITCODE -ne 0 -or $remote -cne $commit) { throw 'Check gh authentication and push the built commit to main first.' }
    $latest = gh release view --repo $repo --json tagName --jq '.tagName'
    if ($LASTEXITCODE -ne 0 -or [version]$latest.TrimStart('v') -ge [version]$version) {
        throw 'Could not confirm a strictly newer release.'
    }
    $tags = git ls-remote --tags "https://github.com/$repo.git" "refs/tags/$tag"
    if ($LASTEXITCODE -ne 0 -or $tags) { throw "Cannot confirm that $tag is unused." }
    $notes = [IO.File]::ReadAllText("$PSScriptRoot\release-template.md").Replace('{tag}', $tag).
        Replace('{notes}', [IO.File]::ReadAllText("$PSScriptRoot\notes.md").Trim()).
        Replace('{sha256}', $files['SmartRemote-Setup-x64.exe'])
    $notesPath = Join-Path $dir 'release-notes.md'
    [IO.File]::WriteAllText($notesPath, $notes, [Text.UTF8Encoding]::new($false))
    gh release create $tag @assets --repo $repo --target $commit --latest --title "Smart Remote $tag" --notes-file $notesPath
    if ($LASTEXITCODE -ne 0) { throw 'Publishing failed. Check GitHub for a draft before retrying.' }
} finally { Pop-Location }
